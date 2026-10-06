#include "config.h"

#include <windows.h>

#include <algorithm>
#include <cwctype>

#include "keys.h"

namespace kf {
namespace {

std::wstring trim(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && iswspace(s[a])) ++a;
    while (b > a && iswspace(s[b - 1])) --b;
    return s.substr(a, b - a);
}

std::wstring lower(std::wstring s) {
    for (wchar_t& c : s) c = (wchar_t)towlower(c);
    return s;
}

bool startsWith(const std::wstring& s, const wchar_t* prefix) { return s.rfind(prefix, 0) == 0; }

bool parseInt(const std::wstring& s, int& out) {
    if (s.empty()) return false;
    wchar_t* end = nullptr;
    long v = wcstol(s.c_str(), &end, 10);
    if (*end != 0) return false;
    out = (int)v;
    return true;
}

// Index of the first `ch` that is outside a quoted string, or npos.
size_t findOutsideQuotes(const std::wstring& s, wchar_t ch) {
    bool quoted = false;
    for (size_t i = 0; i < s.size(); ++i) {
        wchar_t c = s[i];
        if (quoted) {
            if (c == L'\\') ++i;
            else if (c == L'"') quoted = false;
        } else if (c == L'"') {
            quoted = true;
        } else if (c == ch) {
            return i;
        }
    }
    return std::wstring::npos;
}

// Splits on whitespace, keeping quoted strings (and their quotes) inside one token.
std::vector<std::wstring> tokenize(const std::wstring& s) {
    std::vector<std::wstring> out;
    std::wstring cur;
    bool quoted = false;
    for (size_t i = 0; i < s.size(); ++i) {
        wchar_t c = s[i];
        if (quoted) {
            cur += c;
            if (c == L'\\' && i + 1 < s.size()) cur += s[++i];
            else if (c == L'"') quoted = false;
        } else if (iswspace(c)) {
            if (!cur.empty()) out.push_back(std::move(cur)), cur.clear();
        } else {
            if (c == L'"') quoted = true;
            cur += c;
        }
    }
    if (!cur.empty()) out.push_back(std::move(cur));
    return out;
}

bool unquote(const std::wstring& tok, std::wstring& out) {
    if (tok.size() < 2 || tok.front() != L'"' || tok.back() != L'"') return false;
    out.clear();
    for (size_t i = 1; i + 1 < tok.size(); ++i) {
        wchar_t c = tok[i];
        if (c == L'\\' && i + 2 < tok.size()) {
            wchar_t n = tok[++i];
            out += n == L'n' ? L'\n' : n == L't' ? L'\t' : n;
        } else {
            out += c;
        }
    }
    return true;
}

std::vector<std::wstring> split(const std::wstring& s, wchar_t sep) {
    std::vector<std::wstring> out;
    size_t start = 0;
    for (;;) {
        size_t p = s.find(sep, start);
        out.push_back(s.substr(start, p == std::wstring::npos ? p : p - start));
        if (p == std::wstring::npos) break;
        start = p + 1;
    }
    return out;
}

int intern(std::vector<std::wstring>& list, const std::wstring& name) {
    for (size_t i = 0; i < list.size(); ++i)
        if (list[i] == name) return (int)i;
    list.push_back(name);
    return (int)list.size() - 1;
}

// A step as written in the config, before taps are expanded into down/wait/up.
struct Proto {
    enum Type { Tap, Down, Up, Text, Wait, Move, Scroll, HScroll, Run, Command };
    Type type = Tap;
    std::vector<uint16_t> keys;
    int a = 0, b = 0, count = 1;
    std::wstring text;
};

struct Section {
    bool settings = false;
    bool valid = true;
    int profile = -1, app = -1, layer = -1;
    int pressMs = -1;  // -1 = use the global setting
};

struct Parser {
    Config& cfg;
    int line = 0;

    void error(const std::wstring& msg) {
        cfg.errors.push_back(L"line " + std::to_wstring(line) + L": " + msg);
    }

    // "ctrl+shift+t" -> the keys to press, in order.
    bool parseCombo(const std::wstring& text, std::vector<uint16_t>& keys) {
        for (const std::wstring& part : split(text, L'+')) {
            uint16_t vk = keyFromName(part);
            if (!vk) {
                error(L"unknown key \"" + part + L"\"");
                return false;
            }
            keys.push_back(vk);
        }
        return true;
    }

    bool parseTrigger(std::wstring text, Trigger& t) {
        text = lower(text);
        text.erase(std::remove_if(text.begin(), text.end(), iswspace), text.end());
        if (startsWith(text, L"tap:")) t.type = Trigger::Tap, text = text.substr(4);
        else if (startsWith(text, L"hold:")) t.type = Trigger::Hold, text = text.substr(5);
        else if (startsWith(text, L"double:")) t.type = Trigger::Double, text = text.substr(7);

        if (text.find(L'&') != std::wstring::npos) {
            if (t.type != Trigger::Press) {
                error(L"a chord can't be combined with tap:, hold: or double:");
                return false;
            }
            t.type = Trigger::Chord;
            for (const std::wstring& part : split(text, L'&')) {
                uint16_t vk = keyFromName(part);
                if (!vk || isMouseVk(vk)) {
                    error(L"unknown chord key \"" + part + L"\"");
                    return false;
                }
                if (std::find(t.chord.begin(), t.chord.end(), vk) != t.chord.end()) {
                    error(L"chord lists \"" + part + L"\" twice");
                    return false;
                }
                t.chord.push_back(vk);
            }
            return true;
        }

        std::vector<std::wstring> parts = split(text, L'+');
        for (size_t i = 0; i + 1 < parts.size(); ++i) {
            uint8_t m = modClassFromName(parts[i]);
            if (!m) {
                error(L"\"" + parts[i] + L"\" is not a modifier (use ctrl, shift, alt or win)");
                return false;
            }
            t.mods |= m;
        }
        t.vk = keyFromName(parts.back());
        if (!t.vk) {
            error(L"unknown trigger key \"" + parts.back() + L"\"");
            return false;
        }
        if (isMouseVk(t.vk)) {
            error(L"mouse buttons can be sent but can't be used as triggers");
            return false;
        }
        return true;
    }

    bool parseStep(const std::wstring& tok, Proto& p) {
        std::wstring lt = lower(tok);
        if (tok[0] == L'"') {
            p.type = Proto::Text;
            if (!unquote(tok, p.text)) return error(L"unterminated text " + tok), false;
            return true;
        }
        if (startsWith(lt, L"wait:")) {
            p.type = Proto::Wait;
            if (!parseInt(lt.substr(5), p.a) || p.a < 0 || p.a > 600000)
                return error(L"wait needs milliseconds, e.g. wait:50"), false;
            return true;
        }
        if (startsWith(lt, L"down:") || startsWith(lt, L"up:")) {
            bool down = lt[0] == L'd';
            p.type = down ? Proto::Down : Proto::Up;
            std::wstring name = lt.substr(down ? 5 : 3);
            uint16_t vk = keyFromName(name);
            if (!vk) return error(L"unknown key \"" + name + L"\""), false;
            p.keys.push_back(vk);
            return true;
        }
        if (startsWith(lt, L"move:")) {
            p.type = Proto::Move;
            std::vector<std::wstring> xy = split(lt.substr(5), L',');
            if (xy.size() != 2 || !parseInt(xy[0], p.a) || !parseInt(xy[1], p.b))
                return error(L"move needs two numbers, e.g. move:10,-5"), false;
            return true;
        }
        if (startsWith(lt, L"scroll:") || startsWith(lt, L"hscroll:")) {
            bool horizontal = lt[0] == L'h';
            p.type = horizontal ? Proto::HScroll : Proto::Scroll;
            if (!parseInt(lt.substr(horizontal ? 8 : 7), p.a))
                return error(L"scroll needs a number of notches, e.g. scroll:-3"), false;
            return true;
        }
        if (startsWith(lt, L"run:")) {
            p.type = Proto::Run;
            std::wstring arg = tok.substr(4);
            if (!arg.empty() && arg[0] == L'"') {
                if (!unquote(arg, p.text)) return error(L"unterminated text " + arg), false;
            } else {
                p.text = arg;
            }
            if (p.text.empty()) return error(L"run needs a program, file or URL"), false;
            return true;
        }
        if (startsWith(lt, L"do:")) {
            p.type = Proto::Command;
            std::wstring what = lt.substr(3);
            p.a = what == L"pause" ? CmdPause : what == L"reload" ? CmdReload : what == L"exit" ? CmdExit : 0;
            if (!p.a) return error(L"unknown command \"" + what + L"\" (use pause, reload or exit)"), false;
            return true;
        }
        if (startsWith(lt, L"profile:")) {
            p.type = Proto::Command;
            p.a = CmdProfile;
            std::wstring name = lt.substr(8);
            if (name.empty()) return error(L"profile needs a name"), false;
            p.b = intern(cfg.profiles, name);
            return true;
        }
        // Plain key or shortcut, optionally repeated: "down", "ctrl+c", "down*3".
        p.type = Proto::Tap;
        std::wstring combo = lt;
        size_t star = lt.find(L'*');
        if (star != std::wstring::npos) {
            if (!parseInt(lt.substr(star + 1), p.count) || p.count < 1 || p.count > 1000)
                return error(L"bad repeat count in \"" + tok + L"\""), false;
            combo = lt.substr(0, star);
        }
        return parseCombo(combo, p.keys);
    }

    bool parseAction(std::wstring text, const Section& sec, Action& act) {
        int hz = cfg.turboHz;
        int rulePressMs = -1;
        for (;;) {
            std::wstring lt = lower(text);
            if (startsWith(lt, L"press:")) {
                if (rulePressMs >= 0)
                    return error(L"press timing can only be specified once"), false;
                size_t end = lt.find_first_of(L" \t\r\n");
                std::wstring value = lt.substr(6, end == std::wstring::npos ? end : end - 6);
                if (!parseInt(value, rulePressMs) || rulePressMs < 0 || rulePressMs > 1000)
                    return error(L"press timing must be from 0 to 1000 ms, e.g. press:80"), false;
                text = end == std::wstring::npos ? L"" : trim(text.substr(end));
            } else if (startsWith(lt, L"toggle:")) {
                act.toggle = true;
                text = trim(text.substr(7));
            } else if (startsWith(lt, L"turbo:")) {
                act.turbo = true;
                text = trim(text.substr(6));
            } else if (startsWith(lt, L"turbo@")) {
                size_t colon = lt.find(L':');
                if (colon == std::wstring::npos || !parseInt(lt.substr(6, colon - 6), hz) || hz < 1 || hz > 1000)
                    return error(L"turbo rate must look like turbo@30: (1-1000 per second)"), false;
                act.turbo = true;
                text = trim(text.substr(colon + 1));
            } else {
                break;
            }
        }

        std::vector<std::wstring> toks = tokenize(text);
        if (toks.empty()) return error(L"missing action"), false;

        std::wstring first = lower(toks[0]);
        if (first == L"none") {
            if (toks.size() > 1 || act.turbo || act.toggle || rulePressMs >= 0)
                return error(L"\"none\" must be the whole action"), false;
            act.kind = Action::Block;
            return true;
        }
        if (startsWith(first, L"layer:")) {
            if (toks.size() > 1 || act.turbo || rulePressMs >= 0)
                return error(L"layer:name must be the whole action"), false;
            std::wstring name = first.substr(6);
            if (name.empty()) return error(L"layer needs a name"), false;
            act.kind = Action::Layer;
            act.layer = intern(cfg.layers, name);
            return true;
        }

        std::vector<Proto> protos;
        int taps = 0;
        for (const std::wstring& tok : toks) {
            if (startsWith(lower(tok), L"layer:") || lower(tok) == L"none")
                return error(L"\"" + tok + L"\" must be the whole action"), false;
            Proto p;
            if (!parseStep(tok, p)) return false;
            if (p.type == Proto::Tap) taps += p.count;
            protos.push_back(std::move(p));
        }

        if (rulePressMs >= 0 && act.turbo)
            return error(L"press timing cannot be combined with turbo"), false;
        if (rulePressMs >= 0 && taps == 0)
            return error(L"press timing only applies to generated key presses"), false;
        if (!act.turbo && protos.size() == 1 && protos[0].type == Proto::Tap && protos[0].count == 1) {
            if (rulePressMs >= 0)
                return error(L"press timing only applies to repeated or multi-step key presses"), false;
            act.kind = Action::Hold;
            act.holdKeys = protos[0].keys;
            return true;
        }
        if (act.toggle && !act.turbo)
            return error(L"toggle: works with a single key or shortcut, a layer, or turbo:"), false;

        act.kind = Action::Sequence;
        int press = rulePressMs >= 0 ? rulePressMs : sec.pressMs >= 0 ? sec.pressMs : cfg.pressMs;
        if (act.turbo) {
            act.periodUs = 1000000 / hz;
            // Turbo splits each period evenly between held and released, so a game that
            // checks the keyboard once per frame sees both halves.
            press = act.periodUs / 1000 / (2 * std::max(1, taps));
        }

        auto steps = std::make_shared<std::vector<Step>>();
        auto add = [&](Step::Type type, uint16_t vk = 0, int a = 0, int b = 0) {
            Step s;
            s.type = type, s.vk = vk, s.a = a, s.b = b;
            steps->push_back(std::move(s));
        };
        for (size_t i = 0; i < protos.size(); ++i) {
            const Proto& p = protos[i];
            bool last = i + 1 == protos.size();
            switch (p.type) {
                case Proto::Tap:
                    for (int n = 0; n < p.count; ++n) {
                        for (uint16_t vk : p.keys) add(Step::KeyDown, vk);
                        if (press) add(Step::Wait, 0, press);
                        for (size_t k = p.keys.size(); k-- > 0;) add(Step::KeyUp, p.keys[k]);
                        if (press && !(last && n + 1 == p.count)) add(Step::Wait, 0, press);
                    }
                    break;
                case Proto::Down: add(Step::KeyDown, p.keys[0]); break;
                case Proto::Up: add(Step::KeyUp, p.keys[0]); break;
                case Proto::Wait: add(Step::Wait, 0, p.a); break;
                case Proto::Move: add(Step::Move, 0, p.a, p.b); break;
                case Proto::Scroll: add(Step::Scroll, 0, p.a); break;
                case Proto::HScroll: add(Step::HScroll, 0, p.a); break;
                case Proto::Command: add(Step::Command, 0, p.a, p.b); break;
                case Proto::Text:
                    add(Step::Text);
                    steps->back().text = p.text;
                    break;
                case Proto::Run:
                    add(Step::Wait);  // launching a program must not happen inside the keyboard hook
                    add(Step::Run);
                    steps->back().text = p.text;
                    break;
            }
        }

        bool instant = true, keysOnly = true, commandsOnly = true;
        for (const Step& s : *steps) {
            if (s.type == Step::Wait) instant = false;
            if (s.type == Step::Text || s.type == Step::Run || s.type == Step::Command) keysOnly = false;
            if (s.type != Step::Command) commandsOnly = false;
        }
        act.repeatable = instant && keysOnly && !act.turbo;
        act.loops = !instant && keysOnly && !act.turbo;
        act.control = commandsOnly;
        act.steps = std::move(steps);
        return true;
    }

    bool parseSection(const std::wstring& header, Section& sec) {
        sec = Section{};
        std::vector<std::wstring> toks = tokenize(lower(header));
        if (toks.empty()) return error(L"empty section name"), false;
        for (const std::wstring& t : toks) {
            if (t == L"settings" && toks.size() == 1) sec.settings = true;
            else if (t == L"global") continue;
            else if (startsWith(t, L"profile:") && t.size() > 8) sec.profile = intern(cfg.profiles, t.substr(8));
            else if (startsWith(t, L"app:") && t.size() > 4) sec.app = intern(cfg.apps, t.substr(4));
            else if (startsWith(t, L"layer:") && t.size() > 6) sec.layer = intern(cfg.layers, t.substr(6));
            else if (startsWith(t, L"press:")) {
                if (!parseInt(t.substr(6), sec.pressMs) || sec.pressMs < 0 || sec.pressMs > 1000)
                    return error(L"press needs milliseconds, e.g. press:20"), false;
            } else {
                return error(L"unknown section part \"" + t + L"\""), false;
            }
        }
        return true;
    }

    void parseSetting(const std::wstring& key, const std::wstring& value) {
        auto number = [&](int& out, int lo, int hi) {
            int v;
            if (!parseInt(value, v) || v < lo || v > hi)
                error(key + L" must be a number from " + std::to_wstring(lo) + L" to " + std::to_wstring(hi));
            else
                out = v;
        };
        auto flag = [&](bool& out) {
            if (value == L"true" || value == L"yes" || value == L"1") out = true;
            else if (value == L"false" || value == L"no" || value == L"0") out = false;
            else error(key + L" must be true or false");
        };
        if (key == L"tap_ms") number(cfg.tapMs, 50, 2000);
        else if (key == L"double_ms") number(cfg.doubleMs, 50, 2000);
        else if (key == L"chord_ms") number(cfg.chordMs, 5, 500);
        else if (key == L"press_ms") number(cfg.pressMs, 0, 1000);
        else if (key == L"turbo_hz") number(cfg.turboHz, 1, 1000);
        else if (key == L"process_injected") flag(cfg.processInjected);
        else if (key == L"notifications") flag(cfg.notifications);
        else if (key == L"use_driver") flag(cfg.useDriver);
        else if (key == L"start_profile") cfg.startProfile = intern(cfg.profiles, value);
        else error(L"unknown setting \"" + key + L"\"");
    }
};

}  // namespace

std::shared_ptr<Config> parseConfig(const std::wstring& text) {
    auto cfg = std::make_shared<Config>();
    Parser p{*cfg};

    struct Line {
        int no;
        std::wstring text;
    };
    std::vector<Line> lines;
    int no = 0;
    for (const std::wstring& raw : split(text, L'\n')) {
        ++no;
        size_t hash = findOutsideQuotes(raw, L'#');
        std::wstring s = trim(hash == std::wstring::npos ? raw : raw.substr(0, hash));
        if (!s.empty()) lines.push_back({no, std::move(s)});
    }

    // Settings are read first so rules can use them wherever [settings] sits in the file.
    for (int pass = 0; pass < 2; ++pass) {
        Section sec;
        for (const Line& ln : lines) {
            p.line = ln.no;
            const std::wstring& s = ln.text;
            if (s.front() == L'[') {
                if (s.back() != L']') {
                    sec.valid = false;
                    if (pass == 1) p.error(L"section is missing its closing ]");
                    continue;
                }
                size_t before = cfg->errors.size();
                sec.valid = p.parseSection(s.substr(1, s.size() - 2), sec);
                if (pass == 0) cfg->errors.resize(before);
                continue;
            }
            if (!sec.valid || sec.settings != (pass == 0)) continue;

            size_t eq = findOutsideQuotes(s, L'=');
            if (eq == std::wstring::npos) {
                p.error(L"expected \"trigger = action\"");
                continue;
            }
            std::wstring left = trim(s.substr(0, eq)), right = trim(s.substr(eq + 1));
            if (sec.settings) {
                p.parseSetting(lower(left), lower(right));
                continue;
            }
            Rule r;
            r.line = ln.no;
            r.profile = sec.profile, r.app = sec.app, r.layer = sec.layer;
            if (!p.parseTrigger(left, r.trig) || !p.parseAction(right, sec, r.act)) continue;
            cfg->rules.push_back(std::move(r));
        }
    }

    for (size_t i = 0; i < cfg->rules.size(); ++i) {
        const Trigger& t = cfg->rules[i].trig;
        if (t.type == Trigger::Chord)
            for (uint16_t vk : t.chord) cfg->chordByKey[vk].push_back((int)i);
        else
            cfg->byKey[t.vk].push_back((int)i);
    }
    return cfg;
}

std::wstring textTrim(const std::wstring& s) { return trim(s); }
std::wstring textLower(const std::wstring& s) { return lower(s); }
size_t findUnquoted(const std::wstring& s, wchar_t ch) { return findOutsideQuotes(s, ch); }
std::vector<std::wstring> splitTokens(const std::wstring& s) { return tokenize(s); }
bool unquoteText(const std::wstring& token, std::wstring& out) { return unquote(token, out); }

std::wstring utf8ToWide(const char* data, size_t size) {
    if (size >= 3 && (unsigned char)data[0] == 0xEF && (unsigned char)data[1] == 0xBB &&
        (unsigned char)data[2] == 0xBF)
        data += 3, size -= 3;
    if (size == 0) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, data, (int)size, nullptr, 0);
    std::wstring out(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, data, (int)size, out.data(), n);
    return out;
}

std::shared_ptr<Config> loadConfigFile(const std::wstring& path) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return nullptr;
    std::string bytes;
    char buf[8192];
    DWORD got = 0;
    while (ReadFile(f, buf, sizeof(buf), &got, nullptr) && got) bytes.append(buf, got);
    CloseHandle(f);
    return parseConfig(utf8ToWide(bytes.data(), bytes.size()));
}

}  // namespace kf
