#pragma once
#include <cstdint>

namespace input {

// the console controller's report, analog buttons are 0-255
struct Pad {
    bool connected = false;
    uint16_t buttons = 0;  // dpad up/down/left/right, start, back, left thumb, right thumb
    uint8_t analog[8] = {};  // A B X Y black white left trigger right trigger
    int16_t lx = 0, ly = 0, rx = 0, ry = 0;
};

// Digital buttons eligible for rapid fire. Bits 0-5 are A/B/X/Y/Black/White;
// bits 6-9 are Start/Back/left-stick-click/right-stick-click. D-pad, triggers and
// analog stick axes are deliberately excluded.
struct RapidFireSettings {
    uint16_t buttons = 0;
    uint32_t activation_delay_ms = 1000;
    uint32_t frequency_hz = 10;
};

RapidFireSettings GetRapidFireSettings();
void SetRapidFireSettings(const RapidFireSettings& settings);

void Init();  // window thread, before boot; the game code window starts it earlier
bool AnyController();  // one is connected
uint16_t HeldOnAnyController();  // face buttons as XINPUT_GAMEPAD_A/B/X/Y masks, GameInfo::pad left out
// the controller on that port, then GameInfo::pad
Pad Poll(int port);
void Rumble(int port, uint16_t left, uint16_t right);

}  // namespace input
