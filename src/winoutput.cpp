#include "winoutput.h"

#include <shellapi.h>

#include <mutex>
#include <vector>

#include "keys.h"

namespace kf {

int64_t nowUs() {
    static const int64_t freq = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return f.QuadPart;
    }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return c.QuadPart / freq * 1000000 + c.QuadPart % freq * 1000000 / freq;
}

namespace {

void fillMouseButton(INPUT& in, uint16_t vk, bool down) {
    in.type = INPUT_MOUSE;
    switch (vk) {
        case VK_LBUTTON: in.mi.dwFlags = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP; break;
        case VK_RBUTTON: in.mi.dwFlags = down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP; break;
        case VK_MBUTTON: in.mi.dwFlags = down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP; break;
        default:
            in.mi.dwFlags = down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
            in.mi.mouseData = vk == VK_XBUTTON1 ? XBUTTON1 : XBUTTON2;
    }
    in.mi.dwExtraInfo = kInjectTag;
}

// Keys carry both the virtual key and the hardware scan code, because games that read the
// keyboard through DirectInput or raw input only look at the scan code.
void fillKey(INPUT& in, uint16_t vk, bool down) {
    UINT sc = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC_EX);
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = vk;
    in.ki.wScan = (WORD)(sc & 0xFF);
    in.ki.dwFlags = (down ? 0 : KEYEVENTF_KEYUP) |
                    (((sc & 0xFF00) == 0xE000 || isExtendedVk(vk)) ? KEYEVENTF_EXTENDEDKEY : 0);
    in.ki.dwExtraInfo = kInjectTag;
}

INPUT toInput(const OutEvent& e) {
    INPUT in{};
    switch (e.type) {
        case OutEvent::Key:
            if (isMouseVk(e.vk)) fillMouseButton(in, e.vk, e.down);
            else fillKey(in, e.vk, e.down);
            break;
        case OutEvent::Char:
            in.type = INPUT_KEYBOARD;
            in.ki.wScan = e.vk;
            in.ki.dwFlags = KEYEVENTF_UNICODE | (e.down ? 0 : KEYEVENTF_KEYUP);
            in.ki.dwExtraInfo = kInjectTag;
            break;
        case OutEvent::Move:
            in.type = INPUT_MOUSE;
            in.mi.dx = e.a;
            in.mi.dy = e.b;
            in.mi.dwFlags = MOUSEEVENTF_MOVE;
            in.mi.dwExtraInfo = kInjectTag;
            break;
        case OutEvent::Scroll:
        case OutEvent::HScroll:
            in.type = INPUT_MOUSE;
            in.mi.mouseData = (DWORD)(e.a * WHEEL_DELTA);
            in.mi.dwFlags = e.type == OutEvent::Scroll ? MOUSEEVENTF_WHEEL : MOUSEEVENTF_HWHEEL;
            in.mi.dwExtraInfo = kInjectTag;
            break;
    }
    return in;
}

// ---- Interception driver, loaded from interception.dll at run time ----

struct KeyStroke {
    unsigned short code, state;
    unsigned int information;
};
struct MouseStroke {
    unsigned short state, flags;
    short rolling;
    int x, y;
    unsigned int information;
};
// The library takes every stroke, keyboard or mouse, in a slot the size of a mouse stroke.
union Stroke {
    KeyStroke key;
    MouseStroke mouse;
};

enum : unsigned short { kKeyUp = 0x01, kKeyE0 = 0x02 };

struct Driver {
    HMODULE dll = nullptr;
    void* ctx = nullptr;
    int keyboard = 0, mouse = 0;  // device numbers of a real keyboard and mouse to speak as
    void* (*create)() = nullptr;
    void (*destroy)(void*) = nullptr;
    int (*send)(void*, int, const Stroke*, unsigned) = nullptr;
    unsigned (*hardwareId)(void*, int, void*, unsigned) = nullptr;
} g_drv;

// Keys handed to the driver come back through the keyboard hook looking like real typing.
// The hook asks driverConsume() about each one so they are not remapped a second time.
struct Expected {
    DWORD scan;
    bool extended, down;
    int64_t at;
};
std::mutex g_expectMutex;
std::vector<Expected> g_expected;
std::atomic<int> g_expectedCount{0};

void expect(DWORD scan, bool extended, bool down) {
    std::lock_guard<std::mutex> lock(g_expectMutex);
    g_expected.push_back({scan, extended, down, nowUs()});
    g_expectedCount = (int)g_expected.size();
}

MouseStroke toMouseStroke(const OutEvent& e) {
    MouseStroke m{};
    m.information = (unsigned)kInjectTag;
    switch (e.type) {
        case OutEvent::Key:
            switch (e.vk) {
                case VK_LBUTTON: m.state = e.down ? 0x001 : 0x002; break;
                case VK_RBUTTON: m.state = e.down ? 0x004 : 0x008; break;
                case VK_MBUTTON: m.state = e.down ? 0x010 : 0x020; break;
                case VK_XBUTTON1: m.state = e.down ? 0x040 : 0x080; break;
                default: m.state = e.down ? 0x100 : 0x200; break;
            }
            break;
        case OutEvent::Move: m.x = e.a, m.y = e.b; break;
        case OutEvent::Scroll: m.state = 0x400, m.rolling = (short)(e.a * WHEEL_DELTA); break;
        case OutEvent::HScroll: m.state = 0x800, m.rolling = (short)(e.a * WHEEL_DELTA); break;
        default: break;
    }
    return m;
}

}  // namespace

bool driverStart(const std::wstring& dllPath) {
    if (g_drv.ctx) return true;
    g_drv.dll = LoadLibraryW(dllPath.c_str());
    if (!g_drv.dll) return false;
    g_drv.create = (void* (*)())GetProcAddress(g_drv.dll, "interception_create_context");
    g_drv.destroy = (void (*)(void*))GetProcAddress(g_drv.dll, "interception_destroy_context");
    g_drv.send = (int (*)(void*, int, const Stroke*, unsigned))GetProcAddress(g_drv.dll, "interception_send");
    g_drv.hardwareId = (unsigned (*)(void*, int, void*, unsigned))GetProcAddress(g_drv.dll, "interception_get_hardware_id");
    if (g_drv.create && g_drv.destroy && g_drv.send && g_drv.hardwareId) g_drv.ctx = g_drv.create();  // null without the driver
    if (g_drv.ctx) {
        // Devices 1-10 are keyboards, 11-20 mice; only plugged-in ones have a hardware id.
        wchar_t id[512];
        for (int d = 1; d <= 20; ++d) {
            if (g_drv.hardwareId(g_drv.ctx, d, id, sizeof(id)) == 0) continue;
            if (d <= 10 && !g_drv.keyboard) g_drv.keyboard = d;
            if (d > 10 && !g_drv.mouse) g_drv.mouse = d;
        }
    }
    if (!g_drv.ctx || !g_drv.keyboard) {
        driverStop();
        return false;
    }
    return true;
}

void driverStop() {
    if (g_drv.ctx) g_drv.destroy(g_drv.ctx);
    if (g_drv.dll) FreeLibrary(g_drv.dll);
    g_drv = Driver{};
}

bool driverReady() { return g_drv.ctx != nullptr; }

bool driverConsume(DWORD scanCode, bool extended, bool down) {
    if (g_expectedCount.load(std::memory_order_relaxed) == 0) return false;
    std::lock_guard<std::mutex> lock(g_expectMutex);
    int64_t now = nowUs();
    bool found = false;
    for (auto it = g_expected.begin(); it != g_expected.end();) {
        if (now - it->at > 500000) {
            it = g_expected.erase(it);  // never arrived
        } else if (!found && it->scan == scanCode && it->extended == extended && it->down == down) {
            it = g_expected.erase(it);
            found = true;
        } else {
            ++it;
        }
    }
    g_expectedCount = (int)g_expected.size();
    return found;
}

void WinOutput::send(const OutEvent* ev, size_t n) {
    bool driver = g_drv.ctx && useDriver.load(std::memory_order_relaxed);
    std::vector<INPUT> inputs;
    std::vector<Stroke> keys;
    inputs.reserve(driver ? 0 : n);
    auto flushInputs = [&] {
        if (!inputs.empty()) SendInput((UINT)inputs.size(), inputs.data(), sizeof(INPUT));
        inputs.clear();
    };
    auto flushKeys = [&] {
        if (!keys.empty()) g_drv.send(g_drv.ctx, g_drv.keyboard, keys.data(), (unsigned)keys.size());
        keys.clear();
    };

    for (size_t i = 0; i < n; ++i) {
        const OutEvent& e = ev[i];
        bool isKey = e.type == OutEvent::Key && !isMouseVk(e.vk);
        if (driver && isKey) {
            UINT sc = MapVirtualKeyW(e.vk, MAPVK_VK_TO_VSC_EX);
            if (sc & 0xFF) {
                bool extended = (sc & 0xFF00) == 0xE000 || isExtendedVk(e.vk);
                flushInputs();
                Stroke s{};
                s.key.code = (unsigned short)(sc & 0xFF);
                s.key.state = (unsigned short)((e.down ? 0 : kKeyUp) | (extended ? kKeyE0 : 0));
                s.key.information = (unsigned)kInjectTag;
                expect(sc & 0xFF, extended, e.down);
                keys.push_back(s);
                continue;
            }
        } else if (driver && g_drv.mouse && e.type != OutEvent::Char && !isKey) {
            flushInputs();
            flushKeys();
            Stroke s{};
            s.mouse = toMouseStroke(e);
            g_drv.send(g_drv.ctx, g_drv.mouse, &s, 1);
            continue;
        }
        // Typed text, and keys that have no hardware scan code, always go through SendInput.
        flushKeys();
        inputs.push_back(toInput(e));
    }
    flushKeys();
    flushInputs();
}

void WinOutput::run(const std::wstring& what) {
    // Try the whole string first (a path with spaces, a URL), then split off arguments at
    // each space in turn: "notepad C:\notes.txt", "C:\Program Files\App\app.exe --flag".
    if ((INT_PTR)ShellExecuteW(nullptr, nullptr, what.c_str(), nullptr, nullptr, SW_SHOWNORMAL) > 32) return;
    for (size_t sp = what.find(L' '); sp != std::wstring::npos; sp = what.find(L' ', sp + 1)) {
        std::wstring file = what.substr(0, sp), args = what.substr(sp + 1);
        if ((INT_PTR)ShellExecuteW(nullptr, nullptr, file.c_str(), args.c_str(), nullptr, SW_SHOWNORMAL) > 32)
            return;
    }
}

void WinOutput::command(int cmd, int arg) {
    if (cmdThread) PostThreadMessageW(cmdThread, cmdMessage, (WPARAM)cmd, (LPARAM)arg);
}

}  // namespace kf
