// SPDX-License-Identifier: GPL-2.0-or-later
#include "spartanport_menu_sound.h"
#include "spartanport_game_files.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <thread>
#include <SDL3/SDL.h>

#include "g7221_lib.h"

namespace SpartanMenuSound {
namespace {

using SpartanGameFiles::Bytes, SpartanGameFiles::Little32, SpartanGameFiles::Reader;

// The game's names (its bank commse0). L1/R1 sound like the cursor: the game's own pages do that (its
// character editor and costume pages call 0x7c8f20, sound 0, for them).
constexpr const char* kGameNames[CueCount] = {"S_menu_window1", "S_menu_cursol", "S_menu_cursol3", "S_menu_cursol",
                                              "S_menu_fix",     "S_menu_cancel", "S_menu_error"};

float LittleFloat(const Bytes& b, size_t at) {
    const uint32_t bits = Little32(b, at);
    float value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

// Namco's BNSF with Siren14 sound: 'BNSF' size 'IS14' 'sfmt' size flags channels rate samples ... 'sdat' size
// frames; numbers are big-endian. One channel, 640 samples a frame.
Sound DecodeBnsf(const Bytes& b, size_t at, size_t size) {
    constexpr size_t kFrameSamples = 640;
    const Reader r{b};
    r.Need(at, size);
    if (size < 0x30 || std::memcmp(&b[at], "BNSF", 4) || std::memcmp(&b[at + 8], "IS14sfmt", 8)) {
        throw std::runtime_error("an unknown sound format");
    }
    const size_t format = at + 0x14; // after sfmt and its size
    const unsigned channels = r.U16(format + 2), block = r.U16(format + 16), block_samples = r.U16(format + 18);
    const uint32_t rate = r.U32(format + 4), samples = r.U32(format + 8);
    if (channels != 1 || rate < 8000 || rate > 96000 || block < 0x3c || block > 0x78 || block_samples != kFrameSamples ||
        samples > rate * 10) {
        throw std::runtime_error("an unknown sound layout");
    }
    const size_t data = at + 0x10 + 4 + r.U32(at + 0x10);
    if (data + 8 > at + size || std::memcmp(&b[data], "sdat", 4)) throw std::runtime_error("a sound without data");
    const size_t frames = std::min<size_t>(r.U32(data + 4), at + size - data - 8) / block;
    const std::unique_ptr<g7221_handle, decltype(&g7221_free)> decoder(g7221_init(int(block)), g7221_free);
    if (!decoder) throw std::runtime_error("the sound decoder did not start");
    g7221_reset(decoder.get());
    Sound sound;
    sound.rate = int(rate);
    std::vector<unsigned char> frame(block);
    std::array<int16_t, kFrameSamples> out;
    for (size_t i = 0; i < frames && sound.samples.size() < samples; ++i) {
        std::copy_n(b.begin() + std::ptrdiff_t(data + 8 + i * block), block, frame.begin());
        if (g7221_decode_frame(decoder.get(), frame.data(), out.data()) < 0) throw std::runtime_error("a damaged sound");
        for (const int16_t v : out) sound.samples.push_back(float(v) / 32768.0f);
    }
    sound.samples.resize(std::min<size_t>(sound.samples.size(), samples));
    return sound;
}

// A NUS3 bank: its TOC lists the parts' sizes; TONE names the sounds and says where in PACK they are.
void ReadBank(const Bytes& b, Sounds& sounds) {
    static constexpr unsigned char kBank[] = {'N', 'U', 'S', '3'};
    const auto found = std::search(b.begin(), b.end(), kBank, kBank + 4);
    if (found == b.end()) throw std::runtime_error("no sound bank in the file");
    const size_t bank = size_t(found - b.begin());
    const Reader r{b};
    size_t part = bank + 0x14 + Little32(b, bank + 0x10), tone = 0, pack = 0;
    const uint32_t parts = Little32(b, bank + 0x14);
    for (uint32_t i = 0; i < std::min<uint32_t>(parts, 32); ++i) {
        const size_t entry = bank + 0x18 + 8 * size_t(i);
        r.Need(entry, 8);
        if (!std::memcmp(&b[entry], "TONE", 4)) tone = part + 8;
        if (!std::memcmp(&b[entry], "PACK", 4)) pack = part + 8;
        part += 8 + size_t(Little32(b, entry + 4));
    }
    if (!tone || !pack) throw std::runtime_error("an unknown sound bank");
    const uint32_t count = Little32(b, tone);
    for (uint32_t i = 0; i < std::min<uint32_t>(count, 4096); ++i) {
        size_t at = tone + Little32(b, tone + 4 + 8 * size_t(i));
        if (Little32(b, tone + 8 + 8 * size_t(i)) <= 12) continue; // an empty place
        at += r.U8(at + 7) & 0x80 ? 12 : 8;
        const size_t length = r.U8(at); // with its closing zero
        const std::string_view name = r.Text(at + 1);
        at += (1 + length + 3) & ~size_t(3);
        for (size_t cue = 0; cue < CueCount; ++cue) {
            if (name != kGameNames[cue]) continue;
            sounds[cue] = DecodeBnsf(b, pack + Little32(b, at + 8), Little32(b, at + 12));
            const float decibels = LittleFloat(b, at + 16);
            sounds[cue].gain = decibels >= -60.0f && decibels <= 12.0f ? std::pow(10.0f, decibels / 20.0f) : 1.0f;
        }
    }
}

struct Player {
    std::array<SDL_AudioStream*, CueCount> streams{};
    SDL_AudioDeviceID device = 0;
    Sounds sounds;
    std::atomic<bool> ready{false};
};
Player& ThePlayer() {
    static Player* const player = new Player; // never destroyed: the sound device may outlive the statics
    return *player;
}

void Open(const std::string& folder) {
    Player& p = ThePlayer();
    std::string problem;
    p.sounds = Load(folder, problem);
    int own = 0;
    for (size_t cue = 0; cue < CueCount; ++cue) {
        if (p.sounds[cue].samples.empty()) p.sounds[cue] = Make(Cue(cue));
        else ++own;
    }
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO) || !(p.device = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, nullptr))) {
        std::printf("Menu sounds: no audio device (%s)\n", SDL_GetError());
        return;
    }
    for (size_t cue = 0; cue < CueCount; ++cue) { // one stream each: a new sound does not cut another kind
        const SDL_AudioSpec spec{SDL_AUDIO_F32, 1, p.sounds[cue].rate};
        p.streams[cue] = SDL_CreateAudioStream(&spec, nullptr);
        if (p.streams[cue]) SDL_BindAudioStream(p.device, p.streams[cue]);
    }
    std::printf("Menu sounds: %d of %zu from the game's files%s%s\n", own, CueCount, problem.empty() ? "" : ": ", problem.c_str());
    p.ready = true;
}

} // namespace

Sounds Load(const std::string& folder, std::string& problem) {
    Sounds sounds;
    problem.clear();
    try {
        const Bytes file = SpartanGameFiles::Read(folder, {"sound0.cpk", "sound1.cpk"}, "common.xfbin");
        if (file.empty()) problem = "no archive of the game has them";
        else ReadBank(file, sounds);
    } catch (const std::exception& error) {
        problem = error.what();
    }
    return sounds;
}

Sound Make(Cue cue) {
    struct Shape { float from, to, seconds, level; }; // a falling or rising tone that fades out
    static constexpr Shape shapes[CueCount] = {{420, 840, 0.16f, 0.5f}, {900, 820, 0.05f, 0.45f}, {1200, 1150, 0.035f, 0.4f},
                                               {600, 1000, 0.09f, 0.45f}, {700, 1400, 0.14f, 0.5f}, {760, 420, 0.11f, 0.45f},
                                               {240, 200, 0.16f, 0.5f}};
    const Shape& s = shapes[size_t(cue)];
    Sound sound;
    const int count = int(s.seconds * float(sound.rate));
    float phase = 0.0f;
    for (int i = 0; i < count; ++i) {
        const float t = float(i) / float(count);
        phase += 6.2831853f * std::lerp(s.from, s.to, t) / float(sound.rate);
        const float edge = std::min(1.0f, float(i) / 96.0f) * (1.0f - t) * (1.0f - t); // no click at either end
        sound.samples.push_back(s.level * edge * (std::sin(phase) + 0.3f * std::sin(2.0f * phase)));
    }
    return sound;
}

void Start(const std::string& folder) {
    static std::atomic<bool> started{false};
    if (started.exchange(true)) return;
    const char* mode = std::getenv("SPARTAN_AUDIO");
    if (mode && !std::strcmp(mode, "none")) return;
    std::thread(Open, folder).detach();
}

void Play(Cue cue, int volume) {
    Player& p = ThePlayer();
    if (!p.ready || volume <= 0) return;
    const size_t i = size_t(cue);
    if (cue == Cue::Move || cue == Cue::Change) { // a held button repeats faster than is pleasant to hear
        static std::atomic<int64_t> last{0};
        const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        if (now - last < 70) return;
        last = now;
    }
    SDL_AudioStream* const stream = p.streams[i];
    if (!stream) return;
    constexpr float kLevel = 0.5f; // the recordings reach full scale; the game mixes them under its music
    const Sound& sound = p.sounds[i];
    SDL_SetAudioStreamGain(stream, kLevel * sound.gain * float(std::min(volume, 200)) / 100.0f);
    SDL_ClearAudioStream(stream);
    SDL_PutAudioStreamData(stream, sound.samples.data(), int(sound.samples.size() * sizeof(float)));
    SDL_FlushAudioStream(stream);
}

} // namespace SpartanMenuSound
