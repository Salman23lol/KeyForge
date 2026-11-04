#include "importkeys.h"

#include <windows.h>

#include <cstdlib>
#include <cwctype>
#include <set>

#include "config.h"
#include "json.h"
#include "keys.h"

namespace kf {
namespace {

// Keyboard Mapper's key names (keys/src/keycode.rs), matched without regard to case. Letters,
// digits and F1-F24 are handled in resolveKey.
struct KmKey {
    const wchar_t* name;
    uint16_t vk;
};

const KmKey kKmKeys[] = {
    {L"escape", VK_ESCAPE},      {L"backtick", VK_OEM_3},     {L"minus", VK_OEM_MINUS},
    {L"equals", VK_OEM_PLUS},    {L"backspace", VK_BACK},     {L"leftbracket", VK_OEM_4},
    {L"rightbracket", VK_OEM_6}, {L"backslash", VK_OEM_5},    {L"semicolon", VK_OEM_1},
    {L"quote", VK_OEM_7},        {L"comma", VK_OEM_COMMA},    {L"period", VK_OEM_PERIOD},
    {L"slash", VK_OEM_2},        {L"tab", VK_TAB},            {L"capslock", VK_CAPITAL},
    {L"enter", VK_RETURN},       {L"space", VK_SPACE},        {L"leftshift", VK_LSHIFT},
    {L"rightshift", VK_RSHIFT},  {L"leftctrl", VK_LCONTROL},  {L"rightctrl", VK_RCONTROL},
    {L"leftalt", VK_LMENU},      {L"rightalt", VK_RMENU},     {L"leftwin", VK_LWIN},
    {L"rightwin", VK_RWIN},      {L"menu", VK_APPS},          {L"insert", VK_INSERT},
    {L"delete", VK_DELETE},      {L"home", VK_HOME},          {L"end", VK_END},
    {L"pageup", VK_PRIOR},       {L"pagedown", VK_NEXT},      {L"up", VK_UP},
    {L"down", VK_DOWN},          {L"left", VK_LEFT},          {L"right", VK_RIGHT},
    {L"numpad0", VK_NUMPAD0},    {L"numpad1", VK_NUMPAD1},    {L"numpad2", VK_NUMPAD2},
    {L"numpad3", VK_NUMPAD3},    {L"numpad4", VK_NUMPAD4},    {L"numpad5", VK_NUMPAD5},
    {L"numpad6", VK_NUMPAD6},    {L"numpad7", VK_NUMPAD7},    {L"numpad8", VK_NUMPAD8},
    {L"numpad9", VK_NUMPAD9},    {L"numpadmultiply", VK_MULTIPLY}, {L"numpadadd", VK_ADD},
    {L"numpadsubtract", VK_SUBTRACT}, {L"numpaddecimal", VK_DECIMAL}, {L"numpaddivide", VK_DIVIDE},
    {L"numlock", VK_NUMLOCK},    {L"printscreen", VK_SNAPSHOT}, {L"scrolllock", VK_SCROLL},
    {L"pause", VK_PAUSE},        {L"volumemute", VK_VOLUME_MUTE}, {L"volumedown", VK_VOLUME_DOWN},
    {L"volumeup", VK_VOLUME_UP}, {L"medianext", VK_MEDIA_NEXT_TRACK}, {L"mediaprev", VK_MEDIA_PREV_TRACK},
    {L"mediastop", VK_MEDIA_STOP}, {L"mediaplaypause", VK_MEDIA_PLAY_PAUSE},
    {L"browserback", VK_BROWSER_BACK}, {L"browserforward", VK_BROWSER_FORWARD},
    {L"browserrefresh", VK_BROWSER_REFRESH}, {L"browserhome", VK_BROWSER_HOME},
    {L"launchmail", VK_LAUNCH_MAIL}, {L"launchcalculator", 0xB7 /* VK_LAUNCH_APP2 */},
};

std::wstring lowerOf(std::wstring s) {
    for (wchar_t& c : s) c = (wchar_t)towlower(c);
    return s;
}

std::wstring vkHex(uint16_t vk) {
    wchar_t buf[8];
    swprintf_s(buf, L"vk%02x", vk);
    return buf;
}

// Keyboard Mapper key name -> the virtual-key code. explicitHex is set for "VK_5D" forms.
bool resolveKey(const std::wstring& raw, uint16_t& vk, bool& explicitHex, std::wstring& why) {
    std::wstring n = lowerOf(textTrim(raw));
    explicitHex = false;
    if (n.empty()) return why = L"the key name is empty", false;
    if (n.rfind(L"vk_", 0) == 0) {
        std::wstring hex = n.substr(3);
        wchar_t* end = nullptr;
        long v = hex.empty() ? 0 : wcstol(hex.c_str(), &end, 16);
        if (hex.empty() || *end != 0 || v <= 0) return why = L"\"" + raw + L"\" is not a key code", false;
        if (v > 255) return why = L"KeyForge cannot press key code " + raw + L" (it only knows codes up to 0xFF)", false;
        vk = (uint16_t)v;
        explicitHex = true;
        return true;
    }
    if (n.size() == 1) {
        wchar_t c = n[0];
        if (c >= L'a' && c <= L'z') return vk = (uint16_t)(c - L'a' + 'A'), true;
        if (c >= L'0' && c <= L'9') return vk = (uint16_t)c, true;
    }
    if (n.size() >= 2 && n.size() <= 3 && n[0] == L'f') {
        bool digits = true;
        for (size_t i = 1; i < n.size(); ++i) digits = digits && n[i] >= L'0' && n[i] <= L'9';
        int f = digits ? _wtoi(n.c_str() + 1) : 0;
        if (f >= 1 && f <= 24) return vk = (uint16_t)(VK_F1 + f - 1), true;
    }
    for (const KmKey& k : kKmKeys)
        if (n == k.name) return vk = k.vk, true;
    return why = L"unknown key \"" + raw + L"\"", false;
}

// A key as keyforge.conf writes it. Empty (and why set) if KeyForge cannot use it there.
std::wstring keyText(const std::wstring& raw, bool asTrigger, std::wstring& why) {
    uint16_t vk = 0;
    bool hex = false;
    if (!resolveKey(raw, vk, hex, why)) return L"";
    if (asTrigger && isMouseVk(vk)) return why = L"KeyForge cannot use a mouse button (" + raw + L") as a trigger", L"";
    std::wstring text = hex ? vkHex(vk) : keyName(vk);
    if (keyFromName(text) != vk) return why = L"KeyForge has no name for " + raw, L"";
    return text;
}

// Text the way the config file quotes it (see unquote in config.cpp): \\ \" \n \t.
std::wstring quoteText(const std::wstring& s, bool& droppedControl) {
    std::wstring out = L"\"";
    for (size_t i = 0; i < s.size(); ++i) {
        wchar_t c = s[i];
        if (c == L'\\') out += L"\\\\";
        else if (c == L'"') out += L"\\\"";
        else if (c == L'\n') out += L"\\n";
        else if (c == L'\r') {
            if (i + 1 < s.size() && s[i + 1] == L'\n') continue;  // CR LF types one Enter
            out += L"\\n";
        } else if (c == L'\t') out += L"\\t";
        else if (c < 0x20 || c == 0x7F) droppedControl = true;
        else out += c;
    }
    return out + L"\"";
}

const JsonNode* member(const JsonNode& o, const wchar_t* key) { return o.get(key); }

bool flagOf(const JsonNode* n, bool fallback) {
    if (!n) return fallback;
    if (n->type == JsonNode::Bool) return n->flag;
    if (n->type == JsonNode::Number) return n->number != 0;
    return fallback;
}

std::wstring strOf(const JsonNode* n) { return n && n->type == JsonNode::String ? n->text : L""; }

// Names that end up inside a [section] header cannot hold spaces or brackets.
std::wstring sanitizeName(const std::wstring& name, const wchar_t* fallback) {
    std::wstring out;
    for (wchar_t c : textTrim(name)) {
        bool ok = iswalnum(c) || c == L'_' || c == L'-' || c == L'.';
        wchar_t w = ok ? (wchar_t)towlower(c) : L'-';
        if (w == L'-' && !out.empty() && out.back() == L'-') continue;
        out += w;
    }
    while (!out.empty() && out.back() == L'-') out.pop_back();
    while (!out.empty() && out.front() == L'-') out.erase(out.begin());
    return out.empty() ? fallback : out;
}

// One line of the output and whether it is switched on.
struct Line {
    std::wstring text;
    bool on = true;
};

struct Section {
    std::wstring header;  // "global", "app:game.exe", ...
    std::vector<Line> lines;
};

struct Importer {
    std::vector<std::wstring>& notes;
    std::vector<Section> sections;
    std::set<std::wstring> layerNames;
    int remaps = 0, layers = 0, skipped = 0;

    void note(const std::wstring& s) { notes.push_back(s); }

    // The action half of a rule. Empty (and why set) if it cannot be carried over.
    std::wstring action(const JsonNode* a, std::wstring& why, const std::wstring& ctx) {
        if (!a || a->type != JsonNode::Object) return why = L"there is no action", L"";
        std::wstring kind = lowerOf(strOf(member(*a, L"kind")));
        if (kind == L"block") return L"none";
        if (kind == L"text") {
            const JsonNode* t = member(*a, L"text");
            if (!t || t->type != JsonNode::String) return why = L"the text action has no text", L"";
            bool dropped = false;
            std::wstring q = quoteText(t->text, dropped);
            if (dropped) note(ctx + L": control characters in the text were left out");
            return q;
        }
        if (kind == L"key") {
            const JsonNode* k = member(*a, L"key");
            if (!k || k->type != JsonNode::String) return why = L"the key action has no key", L"";
            std::wstring key = keyText(k->text, false, why);
            if (key.empty()) return L"";
            std::wstring mods;
            if (flagOf(member(*a, L"ctrl"), false)) mods += L"ctrl+";
            if (flagOf(member(*a, L"shift"), false)) mods += L"shift+";
            if (flagOf(member(*a, L"alt"), false)) mods += L"alt+";
            if (flagOf(member(*a, L"win"), false)) mods += L"win+";
            return mods + key;
        }
        return why = L"unknown action kind \"" + kind + L"\"", L"";
    }

    // The remaps of one profile or layer as rule lines. A remap that cannot be carried over
    // is skipped; the rest still come through.
    void remapLines(const JsonNode* list, const std::wstring& ctx, std::vector<Line>& out) {
        if (!list || list->type != JsonNode::Array) return;
        int n = 0;
        for (const JsonNode& r : list->items) {
            ++n;
            std::wstring what = ctx + L" remap " + std::to_wstring(n);
            if (r.type != JsonNode::Object) {
                note(what + L" skipped: not an object");
                ++skipped;
                continue;
            }
            std::wstring from = strOf(member(r, L"from"));
            if (!from.empty()) what = ctx + L" remap " + from;
            std::wstring why;
            std::wstring trig = keyText(from, true, why);
            if (trig.empty()) {
                note(what + L" skipped: " + (why.empty() ? L"it has no \"from\" key" : why));
                ++skipped;
                continue;
            }
            std::wstring to = action(member(r, L"to"), why, what);
            if (to.empty()) {
                note(what + L" skipped: " + why);
                ++skipped;
                continue;
            }
            bool on = flagOf(member(r, L"enabled"), true);
            out.push_back({trig + L" = " + to, on});
            ++remaps;
            const JsonNode* dbl = member(r, L"on_double");
            if (dbl && dbl->type != JsonNode::Null) {
                std::wstring dwhy;
                std::wstring da = action(dbl, dwhy, what);
                if (da.empty()) {
                    note(what + L" double-tap action skipped: " + dwhy);
                    ++skipped;
                } else {
                    out.push_back({L"double:" + trig + L" = " + da, on});
                }
            }
        }
    }

    Section& section(const std::wstring& header) {
        sections.push_back({header, {}});
        return sections.back();
    }

    void profile(const JsonNode& p, int index) {
        std::wstring name = textTrim(strOf(member(p, L"name")));
        if (name.empty()) name = L"Profile " + std::to_wstring(index);
        std::wstring ctx = L"Profile \"" + name + L"\"";
        bool profileOn = flagOf(member(p, L"enabled"), true);
        const JsonNode* remapList = member(p, L"remaps");
        const JsonNode* layerList = member(p, L"layers");
        int declared = (remapList && remapList->type == JsonNode::Array ? (int)remapList->items.size() : 0) +
                       (layerList && layerList->type == JsonNode::Array ? (int)layerList->items.size() : 0);

        // Where the profile's rules go.
        std::vector<std::wstring> targets;
        bool perApp = false;
        const JsonNode* appList = member(p, L"apps");
        int givenApps = 0;
        if (appList && appList->type == JsonNode::Array) {
            for (const JsonNode& a : appList->items) {
                std::wstring exe = lowerOf(textTrim(a.type == JsonNode::String ? a.text : L""));
                if (exe.empty()) continue;
                ++givenApps;
                if (exe.find_first_of(L" \t\r\n[]#\"") != std::wstring::npos) {
                    note(ctx + L": program \"" + exe + L"\" skipped: KeyForge cannot write names with spaces or brackets in a section");
                    continue;
                }
                std::wstring header = L"app:" + exe;
                bool dup = false;
                for (const std::wstring& t : targets) dup = dup || t == header;
                if (!dup) targets.push_back(header);
            }
        }
        if (givenApps > 0) {
            perApp = true;
            if (targets.empty()) {
                note(ctx + L" skipped: none of its programs can be used");
                skipped += declared;
                return;
            }
        } else if (lowerOf(name) == L"default") {
            targets.push_back(L"global");
        } else {
            std::wstring id = sanitizeName(name, L"profile");
            targets.push_back(L"profile:" + id);
            note(ctx + L" has no programs, so its rules are in [profile:" + id +
                 L"]; KeyForge uses them only while that profile is selected (start_profile, or a profile:" + id + L" rule)");
        }

        std::vector<Line> base;
        remapLines(remapList, ctx, base);

        struct LayerOut {
            std::wstring name;
            std::vector<Line> hold, remaps;
        };
        std::vector<LayerOut> layerOuts;
        if (layerList && layerList->type == JsonNode::Array) {
            int ln = 0;
            for (const JsonNode& l : layerList->items) {
                ++ln;
                std::wstring lname = textTrim(strOf(member(l, L"name")));
                if (lname.empty()) lname = L"layer " + std::to_wstring(ln);
                std::wstring lctx = ctx + L" layer \"" + lname + L"\"";
                if (l.type != JsonNode::Object) {
                    note(lctx + L" skipped: not an object");
                    ++skipped;
                    continue;
                }
                std::wstring why;
                std::wstring trig = keyText(strOf(member(l, L"trigger")), true, why);
                if (trig.empty()) {
                    note(lctx + L" skipped: " + (why.empty() ? L"it has no trigger key" : why));
                    ++skipped;
                    continue;
                }
                bool layerOn = flagOf(member(l, L"enabled"), true);

                // Layer names are shared by the whole file, so each one must be unique.
                std::wstring own = sanitizeName(lname, L"layer");
                std::wstring prefixed = sanitizeName(name, L"profile") + L"-" + own;
                std::wstring id = perApp ? prefixed : own;
                if (layerNames.count(id)) id = prefixed;
                for (int k = 2; layerNames.count(id); ++k) id = prefixed + L"-" + std::to_wstring(k);
                layerNames.insert(id);
                if (perApp)
                    note(lctx + L" is [layer:" + id + L"], one section shared by all of the profile's programs");
                else if (id != lowerOf(lname))
                    note(lctx + L" is written as [layer:" + id + L"]");

                LayerOut out;
                out.name = id;
                out.hold.push_back({L"hold:" + trig + L" = layer:" + id, layerOn});
                bool sendsOriginal = flagOf(member(l, L"tap_sends_original"), false);
                const JsonNode* tapAction = member(l, L"tap_action");
                if (!sendsOriginal) {
                    // Keyboard Mapper swallows a tap of the trigger (and ignores tap_action then);
                    // KeyForge would send the key, so say "nothing" explicitly.
                    out.hold.push_back({L"tap:" + trig + L" = none", layerOn});
                    if (tapAction && tapAction->type != JsonNode::Null)
                        note(lctx + L" has a tap_action, but tap_sends_original is off, so Keyboard Mapper never used it; a tap sends nothing");
                } else if (tapAction && tapAction->type != JsonNode::Null) {
                    std::wstring twhy;
                    std::wstring ta = action(tapAction, twhy, lctx);
                    if (ta.empty()) {
                        note(lctx + L" tap action skipped: " + twhy);
                        ++skipped;
                    } else {
                        out.hold.push_back({L"tap:" + trig + L" = " + ta, layerOn});
                    }
                }
                remapLines(member(l, L"remaps"), lctx, out.remaps);
                if (!layerOn)
                    for (Line& r : out.remaps) r.on = false;
                ++layers;
                layerOuts.push_back(std::move(out));
            }
        }

        for (const std::wstring& target : targets) {
            Section& s = section(target);
            for (const Line& b : base) s.lines.push_back(b);
            for (const LayerOut& lo : layerOuts)
                for (const Line& h : lo.hold) s.lines.push_back(h);
        }
        for (const LayerOut& lo : layerOuts) {
            Section& s = section(L"layer:" + lo.name);
            s.lines = lo.remaps;
        }
        // A disabled profile switches off every line it wrote.
        if (!profileOn) {
            size_t first = sections.size() - targets.size() - layerOuts.size();
            for (size_t i = first; i < sections.size(); ++i)
                for (Line& l : sections[i].lines) l.on = false;
        }
        // Drop sections that ended up empty.
        for (size_t i = sections.size(); i-- > 0;)
            if (sections[i].lines.empty()) sections.erase(sections.begin() + i);
    }
};

std::wstring plural(int n, const wchar_t* one, const wchar_t* many) {
    return std::to_wstring(n) + L" " + (n == 1 ? one : many);
}

}  // namespace

bool importKeysJson(const std::wstring& json, std::wstring& confOut, std::vector<std::wstring>& notes) {
    confOut.clear();
    JsonNode root;
    if (!parseJsonTree(json, root) || root.type != JsonNode::Object) {
        notes.push_back(L"This is not a Keyboard Mapper keys.json file (it is not a JSON object).");
        return false;
    }
    const JsonNode* profiles = member(root, L"profiles");
    if (!profiles || profiles->type != JsonNode::Array) {
        notes.push_back(L"This is not a Keyboard Mapper keys.json file (it has no \"profiles\" list).");
        return false;
    }

    Importer imp{notes};
    const JsonNode* enabled = member(root, L"enabled");
    if (enabled && enabled->type == JsonNode::Bool && !enabled->flag)
        notes.push_back(L"Keyboard Mapper had remapping switched off; the rules are imported anyway and are on in KeyForge.");

    std::wstring settings;
    if (const JsonNode* dt = member(root, L"double_tap_ms")) {
        if (dt->type == JsonNode::Number) {
            int ms = (int)dt->number;
            if (ms == 0) {
                notes.push_back(L"double_tap_ms was 0 (use the Windows setting); KeyForge's double_ms is left at its default.");
            } else {
                int clamped = ms < 50 ? 50 : ms > 2000 ? 2000 : ms;
                if (clamped != ms) notes.push_back(L"double_tap_ms " + std::to_wstring(ms) + L" is outside KeyForge's 50-2000 range; using " + std::to_wstring(clamped) + L".");
                settings = L"[settings]\ndouble_ms = " + std::to_wstring(clamped) + L"\n\n";
            }
        }
    }

    int index = 0;
    for (const JsonNode& p : profiles->items) {
        ++index;
        if (p.type != JsonNode::Object) {
            notes.push_back(L"Profile " + std::to_wstring(index) + L" skipped: not an object");
            ++imp.skipped;
            continue;
        }
        imp.profile(p, index);
    }

    std::wstring out = L"# Imported from Keyboard Mapper's keys.json.\n\n" + settings;
    for (const Section& s : imp.sections) {
        bool anyOn = false;
        for (const Line& l : s.lines) anyOn = anyOn || l.on;
        out += (anyOn ? L"[" : L"# [") + s.header + L"]\n";
        for (const Line& l : s.lines) out += (l.on ? L"" : L"# ") + l.text + L"\n";
        out += L"\n";
    }
    confOut = out;

    // The text has to be something KeyForge itself accepts.
    std::shared_ptr<Config> cfg = parseConfig(confOut);
    for (const std::wstring& e : cfg->errors) notes.push_back(L"KeyForge reports a problem in the imported text: " + e);

    notes.push_back(L"Imported " + plural(imp.remaps, L"remap", L"remaps") + L", " + plural(imp.layers, L"layer", L"layers") +
                    L"; " + std::to_wstring(imp.skipped) + L" skipped");
    return true;
}

}  // namespace kf
