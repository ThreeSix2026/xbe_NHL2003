// controllers through SDL: Xbox, PlayStation and Switch pads read into the console controller's report
#include "core/input.h"

#include <algorithm>
#include <fstream>
#include <string>
#include <iterator>
#include <mutex>
#include <utility>

#include <SDL3/SDL.h>

#include "app/app.h"
#include "core/log.h"

namespace input {

namespace {

// a controller takes the lowest free port when it is plugged in and keeps it until it is unplugged
std::mutex g_lock;
bool g_sdl = false;
SDL_Gamepad* g_pads[4] = {};

std::mutex g_rapid_settings_lock;
RapidFireSettings g_rapid_settings;
std::mutex g_rapid_state_lock;
struct RapidFireButtonState {
    uint64_t held_since = 0;
    bool held = false;
};
RapidFireButtonState g_rapid_state[4][10] = {};

// diagnostics: pads.log in the folder the game is run from, started fresh each launch
void Note(const std::string& text) {
    static std::ofstream file("pads.log", std::ios::trunc);
    file << SDL_GetTicks() << " ms: " << text << std::endl;
}

// writes a line whenever the buttons SDL reads from a pad change
void NoteButtons() {
    static uint32_t last[4] = {};
    for (int i = 0; i < 4; i++) {
        uint32_t now = 0;
        if (g_pads[i])
            for (int b = 0; b < 15; b++)
                if (SDL_GetGamepadButton(g_pads[i], SDL_GamepadButton(b))) now |= 1u << b;
        if (now != last[i]) Note("port " + std::to_string(i + 1) + " buttons " + std::to_string(now));
        last[i] = now;
    }
}

void AddPad(SDL_JoystickID id) {
    for (SDL_Gamepad* pad : g_pads)
        if (pad && SDL_GetGamepadID(pad) == id) return;
    SDL_Gamepad** slot = std::find(std::begin(g_pads), std::end(g_pads), nullptr);
    if (slot == std::end(g_pads)) return;
    *slot = SDL_OpenGamepad(id);
    const char* name = *slot ? SDL_GetGamepadName(*slot) : SDL_GetError();
    Note("port " + std::to_string(slot - g_pads + 1) + (*slot ? " opened: " : " failed to open: ") + (name ? name : ""));
    LOGI("input: controller %d %s: %s", int(slot - g_pads) + 1, *slot ? "plugged in" : "failed to open", name ? name : "");
}

void RemovePad(SDL_JoystickID id) {
    for (int i = 0; i < 4; i++) {
        if (!g_pads[i] || SDL_GetGamepadID(g_pads[i]) != id) continue;
        SDL_CloseGamepad(g_pads[i]);
        g_pads[i] = nullptr;
        Note("port " + std::to_string(i + 1) + " unplugged");
        LOGI("input: controller %d unplugged", i + 1);
    }
}

// once a millisecond at most, however many ports and threads read
void UpdatePads() {
    static uint64_t last = 0;
    uint64_t now = SDL_GetTicks();
    if (!g_sdl || now == last) return;
    last = now;
    SDL_PumpEvents();
    SDL_Event e;
    while (SDL_PeepEvents(&e, 1, SDL_GETEVENT, SDL_EVENT_FIRST, SDL_EVENT_LAST) == 1) {
        if (e.type == SDL_EVENT_GAMEPAD_ADDED) AddPad(e.gdevice.which);
        else if (e.type == SDL_EVENT_GAMEPAD_REMOVED) RemovePad(e.gdevice.which);
    }
    NoteButtons();
}

// Apply only to digital controls. The first six Xbox face/shoulder buttons are
// represented as 0/255 in Pad::analog; trigger channels 6/7 are never touched.
void ApplyRapidFire(int port, Pad& p) {
    if (port < 0 || port >= 4) return;

    const RapidFireSettings settings = GetRapidFireSettings();
    const uint64_t now = SDL_GetTicks();
    constexpr uint16_t kButtonMask = (1u << 10) - 1;
    const uint16_t enabled = settings.buttons & kButtonMask;
    const uint32_t delay = settings.activation_delay_ms;
    const uint32_t period = 1000u / std::clamp(settings.frequency_hz, 2u, 20u);

    std::lock_guard lock(g_rapid_state_lock);
    if (!p.connected) {
        for (RapidFireButtonState& state : g_rapid_state[port]) state = {};
        return;
    }

    auto pulse = [&](int index, bool held, auto set_value) {
        RapidFireButtonState& state = g_rapid_state[port][index];
        if (!(enabled & (1u << index)) || !held) {
            state = {};
            return;
        }
        if (!state.held) {
            state.held = true;
            state.held_since = now;
            return;  // preserve the initial ordinary press
        }
        const uint64_t elapsed = now - state.held_since;
        if (elapsed < delay) return;  // normal held input during the delay
        const uint32_t phase = uint32_t((elapsed - delay) % period);
        const bool pressed = phase < (period + 1) / 2;  // 50% duty cycle
        set_value(pressed);
    };

    // A, B, X, Y, Black and White are digital 0/255 values in the first six
    // analog slots. The two actual analog triggers (slots 6 and 7) are untouched.
    for (int i = 0; i < 6; ++i) {
        const bool held = p.analog[i] != 0;
        pulse(i, held, [&](bool pressed) { p.analog[i] = pressed ? 0xFF : 0; });
    }

    // Pad::buttons bits 4-7 are Start, Back and stick clicks. Bits 0-3 (D-pad)
    // are deliberately not read or modified by rapid fire.
    constexpr int kDigitalButtonBits[] = {4, 5, 6, 7};
    for (int i = 0; i < 4; ++i) {
        const int bit = kDigitalButtonBits[i];
        const bool held = (p.buttons & (1u << bit)) != 0;
        pulse(i + 6, held, [&](bool pressed) {
            if (pressed) p.buttons |= uint16_t(1u << bit);
            else p.buttons &= uint16_t(~(1u << bit));
        });
    }
}

}  // namespace

RapidFireSettings GetRapidFireSettings() {
    std::lock_guard lock(g_rapid_settings_lock);
    return g_rapid_settings;
}

void SetRapidFireSettings(const RapidFireSettings& settings) {
    std::lock_guard lock(g_rapid_settings_lock);
    g_rapid_settings.buttons = settings.buttons & ((1u << 10) - 1);
    g_rapid_settings.activation_delay_ms = std::clamp(settings.activation_delay_ms, 0u, 5000u);
    g_rapid_settings.frequency_hz = std::clamp(settings.frequency_hz, 2u, 20u);
}

void Init() {
    if (g_sdl) return;  // started already for the game code window
    // WGI reads the triggers apart and HIDAPI takes PlayStation and Switch pads. Reads come from the guest's threads,
    // so SDL's own thread takes the device notices.
    SDL_SetHint(SDL_HINT_JOYSTICK_THREAD, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_WGI, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_RAWINPUT, "0");
    SDL_SetHint(SDL_HINT_XINPUT_ENABLED, "0");
    SDL_SetHint(SDL_HINT_JOYSTICK_DIRECTINPUT, "0");
    if (!SDL_Init(SDL_INIT_GAMEPAD)) {
        LOGE("input: SDL failed to start, no controllers: %s", SDL_GetError());
        return;
    }
    int v = SDL_GetVersion();
    LOGI("input: SDL %d.%d.%d", SDL_VERSIONNUM_MAJOR(v), SDL_VERSIONNUM_MINOR(v), SDL_VERSIONNUM_MICRO(v));
    std::lock_guard lock(g_lock);
    g_sdl = true;
    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);
    Note("SDL started, controllers found: " + std::to_string(count));
    if (ids) {
        for (int i = 0; i < count; i++) AddPad(ids[i]);
        SDL_free(ids);
    }
}

Pad Poll(int port) {
    Pad p;
    {
        std::lock_guard lock(g_lock);
        UpdatePads();
        static bool read[4] = {};
        if (port >= 0 && port < 4 && !read[port]) {
            read[port] = true;
            Note("game first read port " + std::to_string(port + 1));
        }
        if (SDL_Gamepad* pad = port >= 0 && port < 4 ? g_pads[port] : nullptr) {
            p.connected = true;
            constexpr SDL_GamepadButton kButtons[] = {
                SDL_GAMEPAD_BUTTON_DPAD_UP,   SDL_GAMEPAD_BUTTON_DPAD_DOWN,  SDL_GAMEPAD_BUTTON_DPAD_LEFT,
                SDL_GAMEPAD_BUTTON_DPAD_RIGHT, SDL_GAMEPAD_BUTTON_START,     SDL_GAMEPAD_BUTTON_BACK,
                SDL_GAMEPAD_BUTTON_LEFT_STICK, SDL_GAMEPAD_BUTTON_RIGHT_STICK};
            for (int i = 0; i < 8; i++) p.buttons |= uint16_t(SDL_GetGamepadButton(pad, kButtons[i]) << i);
            // A B X Y black white
            constexpr SDL_GamepadButton kAnalog[] = {SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST,
                                                     SDL_GAMEPAD_BUTTON_WEST,  SDL_GAMEPAD_BUTTON_NORTH,
                                                     SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER};
            for (int i = 0; i < 6; i++) p.analog[i] = SDL_GetGamepadButton(pad, kAnalog[i]) ? 0xFF : 0;
            auto axis = [&](SDL_GamepadAxis a) { return int(SDL_GetGamepadAxis(pad, a)); };
            // 0 to 32767 into 0 to 255
            p.analog[6] = uint8_t(std::max(axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER), 0) >> 7);
            p.analog[7] = uint8_t(std::max(axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER), 0) >> 7);
            // SDL's sticks have y down
            // not plain negation: -32768 has no positive
            p.lx = int16_t(axis(SDL_GAMEPAD_AXIS_LEFTX));
            p.ly = int16_t(-1 - axis(SDL_GAMEPAD_AXIS_LEFTY));
            p.rx = int16_t(axis(SDL_GAMEPAD_AXIS_RIGHTX));
            p.ry = int16_t(-1 - axis(SDL_GAMEPAD_AXIS_RIGHTY));
        }
    }
    if (app::kGame.pad) app::kGame.pad(port, p);
    ApplyRapidFire(port, p);
    return p;
}

bool AnyController() { return SDL_HasGamepad(); }

uint16_t HeldOnAnyController() {
    constexpr std::pair<SDL_GamepadButton, uint16_t> kFaceButtons[] = {
        {SDL_GAMEPAD_BUTTON_SOUTH, 0x1000}, {SDL_GAMEPAD_BUTTON_EAST, 0x2000},
        {SDL_GAMEPAD_BUTTON_WEST, 0x4000},  {SDL_GAMEPAD_BUTTON_NORTH, 0x8000}};
    std::lock_guard lock(g_lock);
    UpdatePads();
    uint16_t held = 0;
    for (SDL_Gamepad* pad : g_pads)
        for (auto [button, mask] : kFaceButtons)
            if (pad && SDL_GetGamepadButton(pad, button)) held |= mask;
    return held;
}

// the motors run until set again
void Rumble(int port, uint16_t left, uint16_t right) {
    if (app::kGame.rumble) app::kGame.rumble(port, left, right);
    std::lock_guard lock(g_lock);
    if (port >= 0 && port < 4 && g_pads[port]) SDL_RumbleGamepad(g_pads[port], left, right, 0);
}

}  // namespace input
