#pragma once
// Hook watchdog decision (pure, testable).
//
// Windows silently removes a WH_KEYBOARD_LL hook whose callback ever takes longer than
// LowLevelHooksTimeout (common while logon or resume saturates the machine). Nothing tells
// the program; the process keeps running and keys just stop being remapped. The engine
// thread checks every couple of seconds: if the keyboard was used recently but the hook
// has not been called for a while, the hook is presumed dead and is installed again.
#include <cstdint>

namespace hookwatch {

constexpr uint32_t kCheckEveryMs = 2000;  // how often the engine thread looks
constexpr uint32_t kQuietMs = 1500;       // input this recent, but no hook call for this long

// All times are GetTickCount() values (32-bit, wrapping); differences are taken unsigned
// so a wrap does not matter.
//   now        - the current tick
//   lastInput  - GetLastInputInfo().dwTime: the last keyboard or mouse input in the session
//   lastHook   - the last time hookProc ran (0 = never)
//   keyboardActive - GetAsyncKeyState shows some keyboard key (not a mouse button) down or
//                    pressed since the last look. Mouse input alone must not trigger a rehook.
inline bool hookLooksDead(uint32_t now, uint32_t lastInput, uint32_t lastHook, bool keyboardActive,
                          uint32_t quietMs = kQuietMs) {
    if (!keyboardActive) return false;
    if ((uint32_t)(now - lastInput) > quietMs) return false;  // no recent input at all
    // Input happened after the hook last ran, and the hook has been silent long enough.
    if ((int32_t)(lastInput - lastHook) <= 0) return false;
    return (uint32_t)(now - lastHook) > quietMs;
}

// Virtual keys checked with GetAsyncKeyState: keyboard keys only, never mouse buttons.
inline bool isKeyboardVk(int vk) {
    if (vk < 0x08 || vk > 0xFE) return false;
    return true;  // 1,2,4,5,6 (mouse buttons) are below 0x08 already
}

}  // namespace hookwatch
