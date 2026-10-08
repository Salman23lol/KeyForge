#include "confdoc.h"

#include <windows.h>

#include <cwctype>

#include "config.h"

namespace kf {
namespace {

bool startsWith(const std::wstring& s, const wchar_t* prefix) { return s.rfind(prefix, 0) == 0; }

bool isHeader(const std::wstring& trimmed) { return trimmed.size() >= 2 && trimmed.front() == L'[' && trimmed.back() == L']'; }

bool isCommentedHeader(const std::wstring& trimmed) {
    return startsWith(trimmed, L"# [") && trimmed.back() == L']';
}

// Removes the first "#" and the space after it.
std::wstring uncomment(const std::wstring& line) {
    size_t hash = line.find(L'#');
    if (hash == std::wstring::npos) return line;
    size_t len = hash + 1 < line.size() && line[hash + 1] == L' ' ? 2 : 1;
    return line.substr(0, hash) + line.substr(hash + len);
}

void splitRule(const std::wstring& body, std::wstring& trigger, std::wstring& action, std::wstring& note) {
    size_t hash = findUnquoted(body, L'#');
    std::wstring main = textTrim(hash == std::wstring::npos ? body : body.substr(0, hash));
    note = hash == std::wstring::npos ? L"" : textTrim(body.substr(hash + 1));
    size_t eq = findUnquoted(main, L'=');
    trigger = eq == std::wstring::npos ? main : textTrim(main.substr(0, eq));
    action = eq == std::wstring::npos ? L"" : textTrim(main.substr(eq + 1));
}

std::wstring formatRule(const std::wstring& trigger, const std::wstring& action, std::wstring note) {
    for (wchar_t& c : note)
        if (c == L'\r' || c == L'\n') c = L' ';
    std::wstring line = trigger + L" = " + action;
    if (!note.empty()) line += L"    # " + note;
    return line;
}

// "ctrl+shift+t" -> "Ctrl + Shift + T"
std::wstring prettyKeys(const std::wstring& keys, const wchar_t* joiner = L" + ", wchar_t sep = L'+') {
    std::wstring out, part;
    auto flush = [&] {
        if (part.empty()) return;
        part[0] = (wchar_t)towupper(part[0]);
        if (!out.empty()) out += joiner;
        out += part;
        part.clear();
    };
    for (wchar_t c : keys) {
        if (c == sep) flush();
        else if (!iswspace(c)) part += c;
    }
    flush();
    return out;
}

bool isSimpleKeyToken(const std::wstring& tok) {
    return !tok.empty() && tok.find(L':') == std::wstring::npos && tok.find(L'"') == std::wstring::npos;
}

}  // namespace

// ---------------------------------------------------------------- ConfDoc

void ConfDoc::parse(const std::wstring& text) {
    lines_.clear();
    crlf_ = text.find(L"\r\n") != std::wstring::npos;
    size_t start = 0;
    for (;;) {
        size_t end = text.find(L'\n', start);
        std::wstring line = text.substr(start, end == std::wstring::npos ? end : end - start);
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        lines_.push_back(std::move(line));
        if (end == std::wstring::npos) break;
        start = end + 1;
    }
}

std::wstring ConfDoc::text() const {
    std::wstring out;
    for (size_t i = 0; i < lines_.size(); ++i) {
        if (i) out += crlf_ ? L"\r\n" : L"\n";
        out += lines_[i];
    }
    return out;
}

bool ConfDoc::load(const std::wstring& path) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    std::string bytes;
    char buf[8192];
    DWORD got = 0;
    while (ReadFile(f, buf, sizeof(buf), &got, nullptr) && got) bytes.append(buf, got);
    CloseHandle(f);
    parse(utf8ToWide(bytes.data(), bytes.size()));
    return true;
}

bool ConfDoc::save(const std::wstring& path) const {
    std::wstring wide = text();
    std::string bytes;
    if (!wide.empty()) {
        int n = WideCharToMultiByte(CP_UTF8, 0, wide.data(), (int)wide.size(), nullptr, 0, nullptr, nullptr);
        bytes.resize(n);
        WideCharToMultiByte(CP_UTF8, 0, wide.data(), (int)wide.size(), bytes.data(), n, nullptr, nullptr);
    }
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    BOOL ok = WriteFile(f, bytes.data(), (DWORD)bytes.size(), &written, nullptr);
    CloseHandle(f);
    return ok && written == bytes.size();
}

std::wstring ConfDoc::normalizeSection(const std::wstring& section) {
    std::wstring out;
    for (const std::wstring& tok : splitTokens(textLower(section))) {
        if (tok == L"global") continue;
        if (!out.empty()) out += L' ';
        out += tok;
    }
    return out.empty() ? L"global" : out;
}

std::wstring ConfDoc::validate(const std::wstring& section, const std::wstring& trigger, const std::wstring& action) {
    if (textTrim(trigger).empty()) return L"Choose the key that starts this rule.";
    auto cfg = parseConfig(L"[" + section + L"]\n" + trigger + L" = " + action);
    if (!cfg->errors.empty()) {
        std::wstring e = cfg->errors[0];
        size_t colon = e.find(L": ");
        return colon == std::wstring::npos ? e : e.substr(colon + 2);
    }
    return cfg->rules.size() == 1 ? L"" : L"This is not a valid rule.";
}

std::wstring ConfDoc::checkSetting(const std::wstring& key, const std::wstring& value) {
    std::wstring k = textLower(textTrim(key)), v = textLower(textTrim(value));
    // Anything that would not survive as one "key = value" line is turned away here; the
    // parser then judges the name and the range.
    const wchar_t* unsafe = L" \t\r\n=#[]\"";
    if (k.empty() || k.find_first_of(unsafe) != std::wstring::npos) return L"unknown setting \"" + k + L"\"";
    if (v.empty() || v.find_first_of(unsafe) != std::wstring::npos) return k + L" needs a value without spaces";
    auto cfg = parseConfig(L"[settings]\n" + k + L" = " + v);
    if (cfg->errors.empty()) return L"";
    std::wstring e = cfg->errors[0];
    size_t colon = e.find(L": ");
    return colon == std::wstring::npos ? e : e.substr(colon + 2);
}

std::vector<DocRule> ConfDoc::rules() const {
    struct Sec {
        std::wstring name = L"global";
        int line = -1;
        bool commented = false;
    };
    std::vector<DocRule> out;
    Sec live, cur;
    for (int i = 0; i < (int)lines_.size(); ++i) {
        std::wstring s = textTrim(lines_[i]);
        if (s.empty()) continue;
        if (isHeader(s)) {
            live = cur = Sec{normalizeSection(s.substr(1, s.size() - 2)), i, false};
            continue;
        }
        if (isCommentedHeader(s)) {
            cur = Sec{normalizeSection(s.substr(3, s.size() - 4)), i, true};
            continue;
        }
        DocRule r;
        r.line = i;
        if (s[0] == L'#') {
            // A switched-off rule looks like "# trigger = action" and is valid once un-commented.
            if (cur.name == L"settings" || s.size() < 3 || s[1] != L' ' || s[2] == L' ' ||
                s.find(L" = ") == std::wstring::npos)
                continue;
            splitRule(s.substr(2), r.trigger, r.action, r.note);
            if (!validate(cur.name, r.trigger, r.action).empty()) continue;
            r.enabled = false;
            r.section = cur.name, r.headerLine = cur.line, r.headerCommented = cur.commented;
        } else {
            if (live.name == L"settings" || findUnquoted(s, L'=') == std::wstring::npos) continue;
            splitRule(s, r.trigger, r.action, r.note);
            r.section = live.name, r.headerLine = live.line;
        }
        out.push_back(std::move(r));
    }
    return out;
}

std::vector<std::wstring> ConfDoc::sections() const {
    std::vector<std::wstring> out{L"global"};
    for (const std::wstring& raw : lines_) {
        std::wstring s = textTrim(raw), name;
        if (isHeader(s)) name = normalizeSection(s.substr(1, s.size() - 2));
        else if (isCommentedHeader(s)) name = normalizeSection(s.substr(3, s.size() - 4));
        else continue;
        if (name == L"settings") continue;
        bool known = false;
        for (const std::wstring& o : out) known = known || o == name;
        if (!known) out.push_back(name);
    }
    return out;
}

void ConfDoc::setEnabled(const DocRule& r, bool on) {
    if (r.line < 0 || r.line >= (int)lines_.size() || on == r.enabled) return;
    if (on) {
        lines_[r.line] = uncomment(lines_[r.line]);
        if (r.headerCommented && r.headerLine >= 0) lines_[r.headerLine] = uncomment(lines_[r.headerLine]);
    } else {
        lines_[r.line] = L"# " + lines_[r.line];
    }
}

void ConfDoc::remove(const DocRule& r) {
    if (r.line >= 0 && r.line < (int)lines_.size()) lines_.erase(lines_.begin() + r.line);
}

void ConfDoc::add(const std::wstring& section, const std::wstring& trigger, const std::wstring& action,
                  const std::wstring& note, bool enabled) {
    std::wstring target = normalizeSection(section);
    std::wstring line = (enabled ? L"" : L"# ") + formatRule(trigger, action, note);

    int header = -1;
    for (int i = 0; i < (int)lines_.size(); ++i) {
        std::wstring s = textTrim(lines_[i]);
        if (isHeader(s) && normalizeSection(s.substr(1, s.size() - 2)) == target) header = i;
    }
    if (header < 0) {
        while (!lines_.empty() && textTrim(lines_.back()).empty()) lines_.pop_back();
        if (!lines_.empty()) lines_.push_back(L"");
        lines_.push_back(L"[" + target + L"]");
        lines_.push_back(line);
        lines_.push_back(L"");
        return;
    }
    // Goes after the last live rule of the section, ahead of any commented-out examples.
    int pos = header + 1;
    for (int j = header + 1; j < (int)lines_.size(); ++j) {
        std::wstring s = textTrim(lines_[j]);
        if (isHeader(s) || isCommentedHeader(s)) break;
        if (!s.empty() && s[0] != L'#') pos = j + 1;
    }
    lines_.insert(lines_.begin() + pos, line);
}

void ConfDoc::update(const DocRule& old, const std::wstring& section, const std::wstring& trigger,
                     const std::wstring& action, const std::wstring& note) {
    if (old.line < 0 || old.line >= (int)lines_.size()) return;
    if (normalizeSection(section) == old.section) {
        lines_[old.line] = (old.enabled ? L"" : L"# ") + formatRule(trigger, action, note);
    } else {
        remove(old);
        add(section, trigger, action, note, old.enabled);
    }
}

void ConfDoc::duplicate(const DocRule& r) {
    if (r.line < 0 || r.line >= (int)lines_.size()) return;
    // Written out afresh rather than copied, so the copy always reads back as a switched-off
    // rule however the original line was spaced.
    size_t indent = lines_[r.line].find_first_not_of(L" \t");
    std::wstring lead = lines_[r.line].substr(0, indent == std::wstring::npos ? 0 : indent);
    lines_.insert(lines_.begin() + r.line + 1, lead + L"# " + formatRule(r.trigger, r.action, r.note));
}

void ConfDoc::setSetting(const std::wstring& key, const std::wstring& value) {
    std::wstring k = textLower(textTrim(key)), v = textLower(textTrim(value));
    // The parser lets the last line for a key win, so that is the one to change.
    int header = -1, found = -1, lastSetting = -1;
    bool inSettings = false;
    for (int i = 0; i < (int)lines_.size(); ++i) {
        std::wstring s = textTrim(lines_[i]);
        if (isHeader(s)) {
            inSettings = normalizeSection(s.substr(1, s.size() - 2)) == L"settings";
            if (inSettings) header = lastSetting = i;
            continue;
        }
        if (!inSettings || s.empty() || s[0] == L'#') continue;
        lastSetting = i;
        size_t eq = findUnquoted(s, L'=');
        if (eq != std::wstring::npos && textLower(textTrim(s.substr(0, eq))) == k) found = i;
    }

    if (found >= 0) {
        // Only the value is replaced; a comment after it stays in its column when it can.
        std::wstring& line = lines_[found];
        size_t start = line.find_first_not_of(L" \t", findUnquoted(line, L'=') + 1);
        if (start == std::wstring::npos) start = line.size();
        size_t hash = findUnquoted(line, L'#');
        std::wstring head = line.substr(0, start) + v;
        if (hash != std::wstring::npos && hash >= start) {
            head.resize(head.size() + 1 < hash ? hash : head.size() + 2, L' ');
            head += line.substr(hash);
        }
        line = head;
    } else if (header >= 0) {
        lines_.insert(lines_.begin() + lastSetting + 1, k + L" = " + v);
    } else {
        // At the end, where it cannot come between existing rules and their section.
        while (!lines_.empty() && textTrim(lines_.back()).empty()) lines_.pop_back();
        if (!lines_.empty()) lines_.push_back(L"");
        lines_.push_back(L"[settings]");
        lines_.push_back(k + L" = " + v);
        lines_.push_back(L"");
    }
}

// ---------------------------------------------------------------- form <-> text

TriggerForm classifyTrigger(const std::wstring& trigger) {
    TriggerForm f;
    std::wstring t = textLower(textTrim(trigger));
    if (startsWith(t, L"tap:")) f.kind = TkTap, t = t.substr(4);
    else if (startsWith(t, L"hold:")) f.kind = TkHold, t = t.substr(5);
    else if (startsWith(t, L"double:")) f.kind = TkDouble, t = t.substr(7);
    else if (t.find(L'&') != std::wstring::npos) f.kind = TkChord;
    f.keys = textTrim(t);
    return f;
}

std::wstring buildTrigger(const TriggerForm& f) {
    std::wstring keys = textLower(textTrim(f.keys));
    switch (f.kind) {
        case TkTap: return L"tap:" + keys;
        case TkHold: return L"hold:" + keys;
        case TkDouble: return L"double:" + keys;
    }
    return keys;
}

std::wstring describeTrigger(const std::wstring& trigger) {
    TriggerForm f = classifyTrigger(trigger);
    switch (f.kind) {
        case TkTap: return L"Tap " + prettyKeys(f.keys);
        case TkHold: return L"Hold " + prettyKeys(f.keys);
        case TkDouble: return L"Double-tap " + prettyKeys(f.keys);
        case TkChord: return prettyKeys(f.keys, L" & ", L'&') + L" together";
    }
    return prettyKeys(f.keys);
}

ActionForm classifyAction(const std::wstring& action) {
    ActionForm f;
    std::wstring original = textTrim(action), text = original;
    int pressMs = -1;
    auto customOriginal = [&] {
        f.kind = AkCustom, f.value = original, f.number = 0, f.pressMs = -1;
        return f;
    };
    if (startsWith(textLower(text), L"press:")) {
        size_t end = text.find_first_of(L" \t\r\n");
        if (end == std::wstring::npos) return customOriginal();
        std::wstring value = text.substr(6, end - 6);
        wchar_t* parsedEnd = nullptr;
        long parsed = wcstol(value.c_str(), &parsedEnd, 10);
        if (value.empty() || *parsedEnd || parsed < 0 || parsed > 1000) return customOriginal();
        pressMs = (int)parsed;
        text = textTrim(text.substr(end));
    }
    f.pressMs = pressMs;
    auto custom = [&] {
        f.kind = AkCustom, f.value = text, f.number = 0, f.pressMs = pressMs;
        return f;
    };

    bool toggle = false, turbo = false;
    int hz = 0;
    for (;;) {
        std::wstring lt = textLower(text);
        if (startsWith(lt, L"toggle:")) {
            toggle = true, text = textTrim(text.substr(7));
        } else if (startsWith(lt, L"turbo:")) {
            turbo = true, text = textTrim(text.substr(6));
        } else if (startsWith(lt, L"turbo@")) {
            size_t colon = lt.find(L':');
            if (colon == std::wstring::npos) return custom();
            turbo = true, hz = _wtoi(lt.c_str() + 6), text = textTrim(text.substr(colon + 1));
        } else {
            break;
        }
    }
    std::vector<std::wstring> toks = splitTokens(text);
    if (toks.empty()) return custom();
    std::wstring first = textLower(toks[0]);

    if (toggle || turbo) {
        if (toks.size() != 1 || !isSimpleKeyToken(first) || first.find(L'*') != std::wstring::npos) return custom();
        f.kind = toggle && turbo ? AkToggleTurbo : turbo ? AkTurbo : AkToggle;
        f.value = first, f.number = hz;
        return f;
    }
    if (toks.size() == 1) {
        if (first == L"none") return f.kind = AkDisable, f;
        if (first == L"do:pause") return f.kind = AkPause, f;
        if (startsWith(first, L"layer:")) return f.kind = AkLayer, f.value = first.substr(6), f;
        if (startsWith(first, L"profile:")) return f.kind = AkProfile, f.value = first.substr(8), f;
        if (toks[0][0] == L'"') {
            std::wstring plain;
            if (!unquoteText(toks[0], plain) || plain.find_first_of(L"\n\t") != std::wstring::npos) return custom();
            return f.kind = AkText, f.value = plain, f;
        }
        if (startsWith(first, L"run:")) {
            std::wstring arg = toks[0].substr(4), plain = arg;
            if (!arg.empty() && arg[0] == L'"' && !unquoteText(arg, plain)) return custom();
            return f.kind = AkRun, f.value = plain, f;
        }
        if (!isSimpleKeyToken(first)) return custom();
        size_t star = first.find(L'*');
        if (star == std::wstring::npos) return f.kind = AkKey, f.value = first, f;
        f.kind = AkRepeat, f.value = first.substr(0, star), f.number = _wtoi(first.c_str() + star + 1);
        return f;
    }
    // "down down down" is the same key pressed several times.
    for (const std::wstring& tok : toks)
        if (textLower(tok) != first || !isSimpleKeyToken(first) || first.find(L'*') != std::wstring::npos)
            return custom();
    f.kind = AkRepeat, f.value = first, f.number = (int)toks.size();
    return f;
}

std::wstring buildAction(const ActionForm& f) {
    std::wstring v = textTrim(f.value), key = textLower(v);
    std::wstring rate = f.number > 0 ? L"turbo@" + std::to_wstring(f.number) + L": " : L"turbo: ";
    std::wstring action;
    auto quoted = [&] {
        std::wstring q = L"\"";
        for (wchar_t c : v) {
            if (c == L'"' || c == L'\\') q += L'\\';
            q += c;
        }
        return q + L"\"";
    };
    switch (f.kind) {
        case AkKey: action = key; break;
        case AkRepeat: action = f.number > 1 ? key + L"*" + std::to_wstring(f.number) : key; break;
        case AkText: action = quoted(); break;
        case AkTurbo: action = rate + key; break;
        case AkToggle: action = L"toggle: " + key; break;
        case AkToggleTurbo: action = L"toggle: " + rate + key; break;
        case AkDisable: action = L"none"; break;
        case AkRun: action = L"run:" + quoted(); break;
        case AkLayer: action = L"layer:" + key; break;
        case AkProfile: action = L"profile:" + key; break;
        case AkPause: action = L"do:pause"; break;
        default: action = v; break;
    }
    return f.pressMs >= 0 ? L"press:" + std::to_wstring(f.pressMs) + L" " + action : action;
}

std::wstring describeAction(const std::wstring& action) {
    ActionForm f = classifyAction(action);
    std::wstring keys = prettyKeys(f.value);
    std::wstring rate = f.number > 0 ? L" (" + std::to_wstring(f.number) + L" per second)" : L"";
    std::wstring description;
    switch (f.kind) {
        case AkKey: description = L"Send " + keys; break;
        case AkRepeat: description = L"Press " + keys + L" " + std::to_wstring(f.number) + L" times"; break;
        case AkText: description = L"Type \"" + f.value + L"\""; break;
        case AkTurbo: description = L"Repeat " + keys + L" while held" + rate; break;
        case AkToggle: description = L"Hold " + keys + L" until pressed again"; break;
        case AkToggleTurbo: description = L"Auto-repeat " + keys + L", on/off" + rate; break;
        case AkDisable: description = L"Nothing (key disabled)"; break;
        case AkRun: description = L"Open " + f.value; break;
        case AkLayer: description = L"Layer \"" + f.value + L"\" while held"; break;
        case AkProfile: description = L"Switch to profile \"" + f.value + L"\""; break;
        case AkPause: description = L"Pause / resume KeyForge"; break;
        default: description = f.value; break;
    }
    if (f.pressMs >= 0) description += L" (" + std::to_wstring(f.pressMs) + L" ms presses)";
    return description;
}

std::wstring describeSection(const std::wstring& section) {
    std::wstring where;
    int pressMs = -1;
    for (const std::wstring& tok : splitTokens(ConfDoc::normalizeSection(section))) {
        if (startsWith(tok, L"press:")) {
            std::wstring value = tok.substr(6);
            bool digits = !value.empty();
            for (wchar_t c : value) digits = digits && c >= L'0' && c <= L'9';
            if (digits) pressMs = _wtoi(value.c_str());
        }
        else if (tok != L"global") where += (where.empty() ? L"" : L" ") + tok;
    }
    if (where.empty()) where = L"Everywhere";
    return pressMs >= 0 ? where + L" (" + std::to_wstring(pressMs) + L" ms default)" : where;
}

}  // namespace kf
