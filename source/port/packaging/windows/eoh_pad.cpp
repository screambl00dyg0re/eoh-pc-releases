// SPDX-License-Identifier: GPL-2.0-or-later
#include "eoh_pad.h"

#include <atomic>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

#include <xinput.h>
#include <SDL3/SDL.h>

namespace {
std::thread g_thread;
std::atomic<bool> g_stop, g_there;
std::mutex g_lock;
std::deque<unsigned> g_changes;

// bin\SDL3.dll, the game's own. Its functions are looked up: the launcher starts without it too.
struct Sdl {
    HMODULE dll = nullptr;
    decltype(&SDL_SetHint) SetHint;
    decltype(&SDL_Init) Init;
    decltype(&SDL_Quit) Quit;
    decltype(&SDL_UpdateGamepads) UpdateGamepads;
    decltype(&SDL_GetGamepads) GetGamepads;
    decltype(&SDL_free) Free;
    decltype(&SDL_OpenGamepad) OpenGamepad;
    decltype(&SDL_CloseGamepad) CloseGamepad;
    decltype(&SDL_GamepadConnected) GamepadConnected;
    decltype(&SDL_GetGamepadID) GetGamepadID;
    decltype(&SDL_GetGamepadButton) GetGamepadButton;
    decltype(&SDL_GetGamepadAxis) GetGamepadAxis;

    template <typename T>
    bool Find(T& function, const char* name) {
        function = reinterpret_cast<T>(reinterpret_cast<void*>(GetProcAddress(dll, name)));
        return function != nullptr;
    }
    bool Open() {
        std::wstring path(32768, L'\0');
        const DWORD length = GetModuleFileNameW(nullptr, path.data(), DWORD(path.size()));
        path.resize(length);
        const size_t slash = path.rfind(L'\\');
        if (!length || slash == std::wstring::npos) return false;
        path = path.substr(0, slash) + L"\\bin\\SDL3.dll";
        dll = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!dll) return false;
        if (Find(SetHint, "SDL_SetHint") && Find(Init, "SDL_Init") && Find(Quit, "SDL_Quit") && Find(UpdateGamepads, "SDL_UpdateGamepads") &&
            Find(GetGamepads, "SDL_GetGamepads") && Find(Free, "SDL_free") && Find(OpenGamepad, "SDL_OpenGamepad") &&
            Find(CloseGamepad, "SDL_CloseGamepad") && Find(GamepadConnected, "SDL_GamepadConnected") && Find(GetGamepadID, "SDL_GetGamepadID") &&
            Find(GetGamepadButton, "SDL_GetGamepadButton") && Find(GetGamepadAxis, "SDL_GetGamepadAxis")) {
            SetHint(SDL_HINT_JOYSTICK_THREAD, "1");                  // notices a controller that is plugged in later
            SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1"); // SDL doesn't know our window; Read() looks at it
            if (Init(SDL_INIT_GAMEPAD)) return true;
            Quit();
        }
        FreeLibrary(dll);
        dll = nullptr;
        return false;
    }
};

struct XInput {
    HMODULE dll = nullptr;
    decltype(&XInputGetState) GetState = nullptr;
    ULONGLONG next[XUSER_MAX_COUNT] = {}; // asking for one that isn't there is slow: only now and then

    void Open() {
        dll = LoadLibraryW(L"xinput1_4.dll");
        if (dll) GetState = reinterpret_cast<decltype(GetState)>(reinterpret_cast<void*>(GetProcAddress(dll, "XInputGetState")));
    }
    unsigned Read(bool& there) {
        unsigned held = 0;
        for (DWORD i = 0; GetState && i < XUSER_MAX_COUNT; ++i) {
            XINPUT_STATE s{};
            const ULONGLONG now = GetTickCount64();
            if (now < next[i]) continue;
            if (GetState(i, &s) != ERROR_SUCCESS) {
                next[i] = now + 1500 + i * 100;
                continue;
            }
            there = true;
            const struct { WORD button; unsigned bit; } map[] = {
                {XINPUT_GAMEPAD_DPAD_UP, EOH_PAD_UP}, {XINPUT_GAMEPAD_DPAD_DOWN, EOH_PAD_DOWN}, {XINPUT_GAMEPAD_DPAD_LEFT, EOH_PAD_LEFT},
                {XINPUT_GAMEPAD_DPAD_RIGHT, EOH_PAD_RIGHT}, {XINPUT_GAMEPAD_A, EOH_PAD_SOUTH}, {XINPUT_GAMEPAD_B, EOH_PAD_EAST},
                {XINPUT_GAMEPAD_X, EOH_PAD_WEST}, {XINPUT_GAMEPAD_Y, EOH_PAD_NORTH}, {XINPUT_GAMEPAD_LEFT_SHOULDER, EOH_PAD_L1},
                {XINPUT_GAMEPAD_RIGHT_SHOULDER, EOH_PAD_R1}};
            for (const auto& m : map)
                if (s.Gamepad.wButtons & m.button) held |= m.bit;
            const int x = s.Gamepad.sThumbLX, y = s.Gamepad.sThumbLY;
            held |= (x < -16000 ? EOH_PAD_STICK_LEFT : 0) | (x > 16000 ? EOH_PAD_STICK_RIGHT : 0) |
                    (y > 16000 ? EOH_PAD_STICK_UP : 0) | (y < -16000 ? EOH_PAD_STICK_DOWN : 0);
        }
        return held;
    }
};

unsigned ReadSdl(const Sdl& sdl, SDL_Gamepad* pad) {
    const struct { SDL_GamepadButton button; unsigned bit; } map[] = {
        {SDL_GAMEPAD_BUTTON_DPAD_UP, EOH_PAD_UP}, {SDL_GAMEPAD_BUTTON_DPAD_DOWN, EOH_PAD_DOWN}, {SDL_GAMEPAD_BUTTON_DPAD_LEFT, EOH_PAD_LEFT},
        {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, EOH_PAD_RIGHT}, {SDL_GAMEPAD_BUTTON_SOUTH, EOH_PAD_SOUTH}, {SDL_GAMEPAD_BUTTON_EAST, EOH_PAD_EAST},
        {SDL_GAMEPAD_BUTTON_WEST, EOH_PAD_WEST}, {SDL_GAMEPAD_BUTTON_NORTH, EOH_PAD_NORTH}, {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, EOH_PAD_L1},
        {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, EOH_PAD_R1}};
    unsigned held = 0;
    for (const auto& m : map)
        if (sdl.GetGamepadButton(pad, m.button)) held |= m.bit;
    const int x = sdl.GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX), y = sdl.GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY); // y: down is positive
    return held | (x < -16000 ? EOH_PAD_STICK_LEFT : 0) | (x > 16000 ? EOH_PAD_STICK_RIGHT : 0) |
           (y < -16000 ? EOH_PAD_STICK_UP : 0) | (y > 16000 ? EOH_PAD_STICK_DOWN : 0);
}

void Read(HWND window) {
    Sdl sdl;
    XInput xinput;
    SDL_Gamepad* pads[8] = {};
    unsigned before = 0;
    ULONGLONG look = 0;
    bool wait = true; // a button held since before the window came to the front counts from its next press
    xinput.Open();
    const bool have_sdl = sdl.Open();
    while (!g_stop) {
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m); // SDL's hidden window lives here
        bool there = false;
        unsigned held = xinput.Read(there);
        if (have_sdl) {
            sdl.UpdateGamepads();
            const ULONGLONG now = GetTickCount64();
            if (now >= look) {
                look = now + 500;
                for (SDL_Gamepad*& pad : pads)
                    if (pad && !sdl.GamepadConnected(pad)) sdl.CloseGamepad(pad), pad = nullptr;
                int count = 0;
                SDL_JoystickID* ids = sdl.GetGamepads(&count);
                for (int i = 0; ids && i < count; ++i) {
                    SDL_Gamepad** place = nullptr;
                    bool open = false;
                    for (SDL_Gamepad*& pad : pads) {
                        if (pad && sdl.GetGamepadID(pad) == ids[i]) open = true;
                        if (!pad && !place) place = &pad;
                    }
                    if (!open && place) *place = sdl.OpenGamepad(ids[i]);
                }
                sdl.Free(ids);
            }
            for (SDL_Gamepad* pad : pads)
                if (pad) there = true, held |= ReadSdl(sdl, pad);
        }
        if (GetForegroundWindow() != window) wait = true;
        else if (!held) wait = false;
        if (wait) held = 0;
        const bool news = g_there.exchange(there) != there;
        if (held != before) {
            const std::scoped_lock lock(g_lock);
            g_changes.push_back(before = held);
        } else if (!news) {
            Sleep(8);
            continue;
        }
        PostMessageW(window, WM_NULL, 0, 0);
    }
    for (SDL_Gamepad* pad : pads)
        if (pad) sdl.CloseGamepad(pad);
    if (have_sdl) sdl.Quit(), FreeLibrary(sdl.dll);
    if (xinput.dll) FreeLibrary(xinput.dll);
    g_there = false;
}
} // namespace

extern "C" void eoh_pad_start(HWND window) {
    if (g_thread.joinable()) return;
    g_stop = false;
    g_thread = std::thread(Read, window);
}
extern "C" void eoh_pad_stop(void) {
    if (!g_thread.joinable()) return;
    g_stop = true;
    g_thread.join();
    const std::scoped_lock lock(g_lock);
    g_changes.clear();
    g_changes.push_back(0); // nothing stays held
}
extern "C" int eoh_pad_next(unsigned* held) {
    const std::scoped_lock lock(g_lock);
    if (g_changes.empty()) return 0;
    *held = g_changes.front();
    g_changes.pop_front();
    return 1;
}
extern "C" int eoh_pad_there(void) { return g_there; }
