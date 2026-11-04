#include "keys.h"

#include <windows.h>

#include <cwchar>

namespace kf {

const uint16_t kModVks[8] = {VK_LCONTROL, VK_RCONTROL, VK_LSHIFT, VK_RSHIFT,
                             VK_LMENU,    VK_RMENU,    VK_LWIN,   VK_RWIN};

namespace {

struct KeyDef {
    const wchar_t* name;
    uint16_t vk;
};

// The first name listed for a key is the one keyName() reports.
const KeyDef kKeys[] = {
    {L"esc", VK_ESCAPE},          {L"escape", VK_ESCAPE},
    {L"enter", VK_RETURN},        {L"return", VK_RETURN},
    {L"tab", VK_TAB},             {L"space", VK_SPACE},
    {L"backspace", VK_BACK},      {L"bksp", VK_BACK},
    {L"delete", VK_DELETE},       {L"del", VK_DELETE},
    {L"insert", VK_INSERT},       {L"ins", VK_INSERT},
    {L"home", VK_HOME},           {L"end", VK_END},
    {L"pgup", VK_PRIOR},          {L"pageup", VK_PRIOR},
    {L"pgdn", VK_NEXT},           {L"pagedown", VK_NEXT},
    {L"up", VK_UP},               {L"down", VK_DOWN},
    {L"left", VK_LEFT},           {L"right", VK_RIGHT},
    {L"capslock", VK_CAPITAL},    {L"caps", VK_CAPITAL},
    {L"numlock", VK_NUMLOCK},     {L"scrolllock", VK_SCROLL},
    {L"printscreen", VK_SNAPSHOT}, {L"prtsc", VK_SNAPSHOT},
    {L"pausebreak", VK_PAUSE},    {L"apps", VK_APPS},
    {L"menu", VK_APPS},
    {L"lctrl", VK_LCONTROL},      {L"rctrl", VK_RCONTROL},
    {L"lshift", VK_LSHIFT},       {L"rshift", VK_RSHIFT},
    {L"lalt", VK_LMENU},          {L"ralt", VK_RMENU},
    {L"lwin", VK_LWIN},           {L"rwin", VK_RWIN},
    {L"ctrl", VK_LCONTROL},       {L"control", VK_LCONTROL},
    {L"shift", VK_LSHIFT},        {L"alt", VK_LMENU},
    {L"win", VK_LWIN},
    {L"minus", VK_OEM_MINUS},     {L"-", VK_OEM_MINUS},
    {L"equals", VK_OEM_PLUS},
    {L"lbracket", VK_OEM_4},      {L"rbracket", VK_OEM_6},
    {L"backslash", VK_OEM_5},     {L"\\", VK_OEM_5},
    {L"semicolon", VK_OEM_1},     {L";", VK_OEM_1},
    {L"quote", VK_OEM_7},         {L"'", VK_OEM_7},
    {L"backtick", VK_OEM_3},      {L"grave", VK_OEM_3},
    {L"`", VK_OEM_3},
    {L"comma", VK_OEM_COMMA},     {L",", VK_OEM_COMMA},
    {L"period", VK_OEM_PERIOD},   {L"dot", VK_OEM_PERIOD},
    {L".", VK_OEM_PERIOD},
    {L"slash", VK_OEM_2},         {L"/", VK_OEM_2},
    {L"numpadadd", VK_ADD},       {L"numpadsub", VK_SUBTRACT},
    {L"numpadmul", VK_MULTIPLY},  {L"numpaddiv", VK_DIVIDE},
    {L"numpaddot", VK_DECIMAL},
    {L"volumeup", VK_VOLUME_UP},  {L"volumedown", VK_VOLUME_DOWN},
    {L"mute", VK_VOLUME_MUTE},    {L"playpause", VK_MEDIA_PLAY_PAUSE},
    {L"nexttrack", VK_MEDIA_NEXT_TRACK}, {L"prevtrack", VK_MEDIA_PREV_TRACK},
    {L"stopmedia", VK_MEDIA_STOP},
    {L"browserback", VK_BROWSER_BACK}, {L"browserforward", VK_BROWSER_FORWARD},
    {L"lbutton", VK_LBUTTON},     {L"click", VK_LBUTTON},
    {L"rbutton", VK_RBUTTON},     {L"rclick", VK_RBUTTON},
    {L"mbutton", VK_MBUTTON},     {L"mclick", VK_MBUTTON},
    {L"xbutton1", VK_XBUTTON1},   {L"xbutton2", VK_XBUTTON2},
};

bool allDigits(const std::wstring& s, size_t from) {
    if (from >= s.size()) return false;
    for (size_t i = from; i < s.size(); ++i)
        if (s[i] < L'0' || s[i] > L'9') return false;
    return true;
}

}  // namespace

uint16_t keyFromName(const std::wstring& n) {
    if (n.empty()) return 0;
    if (n.size() == 1) {
        wchar_t c = n[0];
        if (c >= L'a' && c <= L'z') return (uint16_t)(c - L'a' + 'A');
        if (c >= L'0' && c <= L'9') return (uint16_t)c;
    }
    for (const KeyDef& k : kKeys)
        if (n == k.name) return k.vk;
    if (n[0] == L'f' && allDigits(n, 1)) {
        int i = _wtoi(n.c_str() + 1);
        if (i >= 1 && i <= 24) return (uint16_t)(VK_F1 + i - 1);
    }
    if (n.rfind(L"numpad", 0) == 0 && n.size() == 7 && n[6] >= L'0' && n[6] <= L'9')
        return (uint16_t)(VK_NUMPAD0 + (n[6] - L'0'));
    if (n.rfind(L"vk", 0) == 0 && n.size() >= 3 && n.size() <= 4) {
        wchar_t* end = nullptr;
        long v = wcstol(n.c_str() + 2, &end, 16);
        if (*end == 0 && v > 0 && v < 256) return (uint16_t)v;
    }
    return 0;
}

std::wstring keyName(uint16_t vk) {
    if ((vk >= 'A' && vk <= 'Z')) return std::wstring(1, (wchar_t)(vk - 'A' + L'a'));
    if (vk >= '0' && vk <= '9') return std::wstring(1, (wchar_t)vk);
    for (const KeyDef& k : kKeys)
        if (k.vk == vk) return k.name;
    if (vk >= VK_F1 && vk <= VK_F24) return L"f" + std::to_wstring(vk - VK_F1 + 1);
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return L"numpad" + std::to_wstring(vk - VK_NUMPAD0);
    wchar_t buf[8];
    swprintf_s(buf, L"vk%02x", vk);
    return buf;
}

uint8_t modClassOf(uint16_t vk) {
    switch (vk) {
        case VK_LCONTROL: case VK_RCONTROL: case VK_CONTROL: return kModCtrl;
        case VK_LSHIFT: case VK_RSHIFT: case VK_SHIFT: return kModShift;
        case VK_LMENU: case VK_RMENU: case VK_MENU: return kModAlt;
        case VK_LWIN: case VK_RWIN: return kModWin;
    }
    return 0;
}

uint8_t modClassFromName(const std::wstring& n) {
    if (n == L"ctrl" || n == L"control") return kModCtrl;
    if (n == L"shift") return kModShift;
    if (n == L"alt") return kModAlt;
    if (n == L"win") return kModWin;
    return 0;
}

std::vector<uint16_t> KeyBits::list() const {
    uint64_t snap[4];
    for (int i = 0; i < 4; ++i) snap[i] = w_[i].load(std::memory_order_relaxed);
    auto has = [&](unsigned vk) { return (snap[vk >> 6] >> (vk & 63) & 1) != 0; };
    std::vector<uint16_t> keys;
    for (uint16_t vk : kModVks)
        if (has(vk)) keys.push_back(vk);
    for (unsigned vk = 1; vk < 256; ++vk) {
        bool isMod = false;
        for (uint16_t m : kModVks) isMod |= m == vk;
        if (has(vk) && !isMod) keys.push_back((uint16_t)vk);
    }
    return keys;
}

bool isMouseVk(uint16_t vk) {
    return vk == VK_LBUTTON || vk == VK_RBUTTON || vk == VK_MBUTTON || vk == VK_XBUTTON1 ||
           vk == VK_XBUTTON2;
}

bool isExtendedVk(uint16_t vk) {
    switch (vk) {
        case VK_UP: case VK_DOWN: case VK_LEFT: case VK_RIGHT:
        case VK_INSERT: case VK_DELETE: case VK_HOME: case VK_END:
        case VK_PRIOR: case VK_NEXT:
        case VK_RCONTROL: case VK_RMENU: case VK_LWIN: case VK_RWIN: case VK_APPS:
        case VK_NUMLOCK: case VK_DIVIDE: case VK_SNAPSHOT:
            return true;
    }
    return false;
}

}  // namespace kf
