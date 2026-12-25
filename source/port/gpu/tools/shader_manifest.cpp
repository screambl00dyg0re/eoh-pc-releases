// SPDX-License-Identifier: GPL-2.0-or-later
// Builds the shader list shipped with the port from recorded caches, and shows what one holds.
//   shader-manifest build --out <file> --serial <id> --game <folder> <cache> [<cache> ...]
//   shader-manifest info <file>
//   shader-manifest import --out <folder> --game <folder> <cache> [<cache> ...]
//     Caches of builds before the inputs were saved (meta version 7): works the inputs out and keeps a shader
//     only when translating it with them gives the very file the game saved. Writes <folder>/<number>.
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>

#include <algorithm>
#include <map>
#include <span>

#include <fmt/format.h>
#include <xxhash.h>

#include "common/serdes.h"
#include "shader_recompiler/dump_index.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/recompiler.h"
#include "shader_recompiler/replay.h"
#include "shader_recompiler/runtime_info.h"
#include "shader_recompiler/specialization.h"
#include "video_core/renderer_vulkan/vk_shader_manifest.h"

namespace fs = std::filesystem;
using namespace Vulkan;

static std::vector<u8> ReadAll(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

static int Build(int argc, char** argv) {
    fs::path out, game;
    std::string serial;
    std::vector<fs::path> caches;
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--out" && i + 1 < argc) {
            out = argv[++i];
        } else if (arg == "--serial" && i + 1 < argc) {
            serial = argv[++i];
        } else if (arg == "--game" && i + 1 < argc) {
            game = argv[++i];
        } else {
            caches.emplace_back(arg);
        }
    }
    if (out.empty() || game.empty() || serial.empty() || caches.empty()) {
        std::fprintf(stderr, "build needs --out, --serial, --game and at least one cache\n");
        return 2;
    }
    const auto profile_bytes = ReadAll(caches[0] / "profile.bin");
    Shader::Profile profile;
    if (!Shader::LoadReplayProfile(profile_bytes, profile)) {
        std::fprintf(stderr, "%s: no usable profile.bin\n", caches[0].string().c_str());
        return 1;
    }

    const auto index = Shader::IndexDump(game);
    Shader::Pools pools;
    const Manifest::Translator translator = [&](const Manifest::Recorded& recorded) {
        const auto location = index.find(recorded.pgm_hash);
        const auto code =
            location == index.end()
                ? std::nullopt
                : Shader::ReadShaderCode(game, location->second, recorded.inputs.code_xxh3);
        if (!code) {
            return std::vector<u32>{};
        }
        Shader::Info info;
        auto spv = Shader::ReplayTranslate(*code, recorded.hw_stage, recorded.sw_stage,
                                           recorded.pgm_hash, recorded.inputs, recorded.spec,
                                           profile, pools, info);
        pools.ReleaseContents();
        return spv;
    };

    Manifest::BuildStats stats;
    std::string error;
    const auto manifest = Manifest::Build(serial, game, caches, translator, stats, error);
    if (!manifest) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }
    const auto bytes = Manifest::Encode(*manifest);
    std::ofstream file(out, std::ios::binary);
    file.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    file.close();
    if (file.fail()) {
        std::fprintf(stderr, "%s: cannot write the shader list\n", out.string().c_str());
        return 1;
    }
    std::printf("%zu programs, %zu permutations, %zu pipelines, %.1f MB; merged %u, no code %u, "
                "over the limit %u, stale keys %u\n",
                manifest->programs.size(), manifest->permutations.size(),
                manifest->pipelines.size(), double(bytes.size()) / 1e6, stats.merged, stats.no_code,
                stats.too_many, stats.stale_keys);
    return 0;
}

static constexpr u32 ImportedMeta = 7;

/// The inputs of a version 7 meta: its buffer is the one a later draw left, and the vertex buffers follow from the
/// recorded number class and swizzle. Not always right, so the result is compared.
static std::optional<Shader::ReplayInputs> WorkOutInputs(const Shader::Info& saved,
                                                         const Shader::StageSpecialization& spec) {
    if (saved.flattened_ud_buf.size() < Shader::ShaderParams::NumShaderUserData) {
        return std::nullopt;
    }
    Shader::ReplayInputs inputs;
    inputs.user_data.assign(saved.flattened_ud_buf.begin(),
                            saved.flattened_ud_buf.begin() + Shader::ShaderParams::NumShaderUserData);
    inputs.flat_ud = saved.flattened_ud_buf;
    if (spec.fetch_shader_data) {
        for (size_t a = 0; a < spec.fetch_shader_data->attributes.size(); ++a) {
            AmdGpu::Buffer buffer{};
            const auto vs =
                a < spec.vs_attribs.size() ? spec.vs_attribs[a] : Shader::VsAttribSpecialization{};
            using Num = AmdGpu::NumberFormat;
            buffer.num_format = u32(vs.num_class == AmdGpu::NumberClass::Uint   ? Num::Uint
                                    : vs.num_class == AmdGpu::NumberClass::Sint ? Num::Sint
                                                                                : Num::Float);
            buffer.data_format = u32(AmdGpu::DataFormat::Format32_32_32_32);
            buffer.dst_sel_x = u32(vs.dst_select.r);
            buffer.dst_sel_y = u32(vs.dst_select.g);
            buffer.dst_sel_z = u32(vs.dst_select.b);
            buffer.dst_sel_w = u32(vs.dst_select.a);
            inputs.fetch_buffers.push_back(buffer);
        }
    }
    return inputs;
}

/// Those builds wrote the session's two motion buffer addresses into the shader: finds them, so that the
/// comparison can use the same ones. The parameters are read at the address and 16 bytes after it.
static bool UseMotionAddresses(std::span<const u32> spv) {
    std::vector<u64> addresses;
    for (size_t i = 5; i < spv.size() && spv[i] >> 16; i += spv[i] >> 16) {
        if ((spv[i] & 0xFFFF) == 43 && spv[i] >> 16 == 5 && i + 4 < spv.size() && spv[i + 4]) {
            addresses.push_back(spv[i + 3] | u64(spv[i + 4]) << 32); // OpConstant, 64 bits
        }
    }
    using Shader::MotionVectors;
    for (const u64 params : addresses) {
        if (std::ranges::find(addresses, params + 16) == addresses.end()) {
            continue;
        }
        for (const u64 positions : addresses) {
            if (positions != params && positions != params + 16) {
                MotionVectors::params_address = params;
                MotionVectors::positions_address = positions;
                return true;
            }
        }
    }
    return false;
}

static int Import(int argc, char** argv) {
    fs::path out, game;
    std::vector<fs::path> caches;
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--out" && i + 1 < argc) {
            out = argv[++i];
        } else if (arg == "--game" && i + 1 < argc) {
            game = argv[++i];
        } else {
            caches.emplace_back(arg);
        }
    }
    if (out.empty() || game.empty() || caches.empty()) {
        std::fprintf(stderr, "import needs --out, --game and at least one cache\n");
        return 2;
    }
    const auto versions = Manifest::CurrentVersions();
    const auto index = Shader::IndexDump(game);
    Shader::Pools pools;
    Shader::MotionVectors::pushed = false; // as those builds translated
    std::map<fs::path, std::vector<u8>> code_files; // read once, used by every recording
    for (size_t n = 0; n < caches.size(); ++n) {
        const auto& cache = caches[n];
        const auto target = out / std::to_string(n);
        Shader::Profile profile;
        if (!Shader::LoadReplayProfile(ReadAll(cache / "profile.bin"), profile)) {
            std::printf("%zu: no usable profile.bin, left out: %s\n", n, cache.string().c_str());
            continue;
        }
        fs::create_directories(target);
        u32 kept{}, different{}, no_code{}, no_inputs{}, keys{};
        for (const auto& entry : fs::directory_iterator(cache)) {
            if (entry.path().extension() == ".key") {
                fs::copy_file(entry.path(), target / entry.path().filename(),
                              fs::copy_options::overwrite_existing);
                ++keys;
                continue;
            }
            if (entry.path().extension() != ".meta") {
                continue;
            }
            auto bytes = ReadAll(entry.path());
            Serialization::Archive ar{std::vector<u8>{bytes}};
            Serialization::Reader meta{ar};
            u32 meta_version{}, binary_version{};
            u64 perm_hash{};
            size_t perm_idx{};
            meta.Read(meta_version);
            meta.Read(binary_version);
            meta.Read(perm_hash);
            meta.Read(perm_idx);
            if (meta_version != ImportedMeta || binary_version != versions.binary) {
                ++no_inputs;
                continue;
            }
            Shader::StageSpecialization spec;
            Shader::Info saved;
            spec.Deserialize(ar);
            saved.Deserialize(ar);
            bytes.resize(bytes.size() - ar.Remaining()); // those files end in a spare byte
            const auto location = index.find(saved.pgm_hash);
            if (location == index.end()) {
                ++no_code;
                continue;
            }
            auto inputs = WorkOutInputs(saved, spec);
            const auto saved_bytes =
                ReadAll(cache / fmt::format("{:#018x}_{}.spv", saved.pgm_hash, perm_idx));
            std::vector<u32> expected(saved_bytes.size() / 4);
            std::memcpy(expected.data(), saved_bytes.data(), expected.size() * 4);
            auto& code_file = code_files[fs::path(location->second.file)];
            if (code_file.empty()) {
                code_file = ReadAll(game / location->second.file);
            }
            std::vector<u32> code(location->second.size / 4);
            std::memcpy(code.data(), code_file.data() + location->second.offset, code.size() * 4);
            const bool motion = saved.hw_stage == Shader::HwStage::Vertex &&
                                spec.runtime_info.hw.vs.motion_vectors;
            if (!inputs || expected.empty() || (motion && !UseMotionAddresses(expected))) {
                ++no_inputs;
                continue;
            }
            inputs->code_size = u32(code.size() * 4);
            inputs->code_xxh3 = XXH3_64bits(code.data(), code.size() * 4);
            Shader::Info info;
            const auto spv = Shader::ReplayTranslate(code, saved.hw_stage, saved.sw_stage,
                                                     saved.pgm_hash, *inputs, spec, profile, pools,
                                                     info);
            pools.ReleaseContents();
            if (spv != expected) {
                ++different;
                continue;
            }
            std::memcpy(bytes.data(), &versions.meta, sizeof(u32));
            Serialization::Archive tail;
            inputs->Serialize(tail);
            const auto tail_bytes = tail.TakeOff();
            bytes.insert(bytes.end(), tail_bytes.begin(), tail_bytes.end());
            const auto path = target / entry.path().filename();
            std::ofstream(path, std::ios::binary)
                .write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
            fs::last_write_time(path, entry.last_write_time());
            ++kept;
        }
        fs::copy_file(cache / "profile.bin", target / "profile.bin",
                      fs::copy_options::overwrite_existing);
        std::printf("%zu: %u kept, %u different, %u without code, %u without inputs, %u keys: %s\n", n,
                    kept, different, no_code, no_inputs, keys, cache.string().c_str());
    }
    return 0;
}

static int Info(const fs::path& path) {
    const auto bytes = ReadAll(path);
    u64 id{};
    const auto manifest = Manifest::Decode(bytes, &id);
    if (!manifest) {
        std::fprintf(stderr, "%s: damaged or of another format\n", path.string().c_str());
        return 1;
    }
    // The game refuses a list made for another shader format without a word: say it here.
    if (manifest->versions != Manifest::CurrentVersions()) {
        std::fprintf(stderr, "%s: made for another shader format, build it again\n",
                     path.string().c_str());
        return 1;
    }
    std::array<u32, 8> stages{};
    u32 title{};
    for (const auto& permutation : manifest->permutations) {
        ++stages[manifest->programs[permutation.program].hw_stage & 7];
        title += permutation.priority == Manifest::PriorityTitle;
    }
    std::printf("%s id %016llx, %.1f MB: %zu programs, %zu permutations (%u title), %zu pipelines\n",
                manifest->serial.c_str(), static_cast<unsigned long long>(id),
                double(bytes.size()) / 1e6, manifest->programs.size(),
                manifest->permutations.size(), title, manifest->pipelines.size());
    for (u32 stage = 0; stage < stages.size(); ++stage) {
        if (stages[stage]) {
            std::printf("  stage %u: %u permutations\n", stage, stages[stage]);
        }
    }
    return 0;
}

int main(int argc, char** argv) {
    if (argc >= 3 && !std::strcmp(argv[1], "build")) {
        return Build(argc, argv);
    }
    if (argc == 3 && !std::strcmp(argv[1], "info")) {
        return Info(argv[2]);
    }
    if (argc >= 3 && !std::strcmp(argv[1], "import")) {
        return Import(argc, argv);
    }
    std::fprintf(stderr, "usage: %s build --out <file> --serial <id> --game <folder> <cache>...\n"
                         "       %s info <file>\n",
                 argv[0], argv[0]);
    return 2;
}
