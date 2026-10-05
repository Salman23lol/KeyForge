#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace kf {

enum Cmd : int { CmdPause = 1, CmdReload, CmdExit, CmdProfile, CmdTaskDone };

// One primitive output operation. Macros are compiled down to a flat list of these.
struct Step {
    enum Type : uint8_t { KeyDown, KeyUp, Text, Wait, Move, Scroll, HScroll, Run, Command };
    Type type = KeyDown;
    uint16_t vk = 0;
    int a = 0;  // Wait: ms, Move: dx, Scroll: notches, Command: Cmd
    int b = 0;  // Move: dy, Command: argument
    std::wstring text;
};

struct Action {
    enum Kind : uint8_t {
        Block,     // swallow the key
        Hold,      // keys go down with the trigger and up with it
        Sequence,  // run the steps once per press (or repeatedly, for turbo)
        Layer,     // a layer is active while the trigger is held
    };
    Kind kind = Block;
    bool turbo = false;
    bool toggle = false;      // first press starts the action, second press stops it
    bool repeatable = false;  // re-fires on keyboard auto-repeat
    bool loops = false;       // timed key presses: starts over while the trigger stays held
    bool control = false;     // only KeyForge commands; still active while paused
    int periodUs = 0;         // turbo period
    int layer = -1;
    std::vector<uint16_t> holdKeys;
    std::shared_ptr<const std::vector<Step>> steps;
};

struct Trigger {
    enum Type : uint8_t { Press, Tap, Hold, Double, Chord };
    Type type = Press;
    uint16_t vk = 0;
    uint8_t mods = 0;
    std::vector<uint16_t> chord;
};

struct Rule {
    Trigger trig;
    int profile = -1;  // -1 = any
    int app = -1;
    int layer = -1;
    Action act;
    int line = 0;
};

struct Config {
    int tapMs = 200;
    int doubleMs = 250;
    int chordMs = 40;
    int pressMs = 0;
    int turboHz = 20;
    bool processInjected = false;
    bool notifications = true;
    bool useDriver = true;  // send through the Interception driver when it is installed
    int startProfile = 0;

    std::vector<std::wstring> profiles{L"default"};
    std::vector<std::wstring> apps;
    std::vector<std::wstring> layers;
    std::vector<Rule> rules;
    std::vector<int> byKey[256];       // non-chord rules, by trigger key
    std::vector<int> chordByKey[256];  // chord rules, listed under every member key
    std::vector<std::wstring> errors;
};

std::shared_ptr<Config> parseConfig(const std::wstring& text);
// Returns null if the file could not be read.
std::shared_ptr<Config> loadConfigFile(const std::wstring& path);
std::wstring utf8ToWide(const char* data, size_t size);

// Text helpers that follow the config file's quoting rules.
std::wstring textTrim(const std::wstring& s);
std::wstring textLower(const std::wstring& s);
size_t findUnquoted(const std::wstring& s, wchar_t ch);       // npos if absent
std::vector<std::wstring> splitTokens(const std::wstring& s);  // whitespace-separated, quotes kept whole
bool unquoteText(const std::wstring& token, std::wstring& out);

}  // namespace kf
