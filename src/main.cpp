// KeyForge: keyboard remapper. This file is the Windows shell around the engine: the
// low-level keyboard hook, the worker that plays timed macros, the tray icon and config
// reloading.
//
// Threads:
//   UI thread      tray icon, menu, the window (webui.cpp or gui.cpp), config file watching,
//                  foreground app
//   engine thread  owns the keyboard hook and the Engine; nothing else touches the Engine
//   worker thread  continues macros after their first wait
#include <windows.h>

#include <commctrl.h>
#include <mmsystem.h>
#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <string>
#include <vector>

#include <commdlg.h>

#include "addon.h"
#include "hookwatch.h"
#include <wtsapi32.h>
#include "app.h"
#include "config.h"
#include "default_config.h"
#include "engine.h"
#include "executor.h"
#include "importkeys.h"
#include "keys.h"
#include "winoutput.h"

using namespace kf;

namespace {

const wchar_t kWindowClass[] = L"KeyForgeTray";
const wchar_t kMutexName[] = L"Local\\KeyForge.SingleInstance";
const wchar_t kAddonMutexName[] = L"Local\\KeyForge.AddonInstance";
const wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

// --import-keys <keys.json> [--config <out>]: converts Keyboard Mapper's keys.json into a
// keyforge.conf and exits. Runs before any hook, tray icon or single-instance check.
void say(const std::wstring& line) {
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!out || out == INVALID_HANDLE_VALUE) {
        AttachConsole(ATTACH_PARENT_PROCESS);
        out = GetStdHandle(STD_OUTPUT_HANDLE);
    }
    if (!out || out == INVALID_HANDLE_VALUE) return;
    std::wstring text = line + L"\r\n";
    DWORD n = 0, mode = 0;
    if (GetConsoleMode(out, &mode)) {
        WriteConsoleW(out, text.data(), (DWORD)text.size(), &n, nullptr);
    } else {
        int bytes = WideCharToMultiByte(CP_UTF8, 0, text.data(), (int)text.size(), nullptr, 0, nullptr, nullptr);
        std::string utf8(bytes, 0);
        WideCharToMultiByte(CP_UTF8, 0, text.data(), (int)text.size(), utf8.data(), bytes, nullptr, nullptr);
        WriteFile(out, utf8.data(), (DWORD)utf8.size(), &n, nullptr);
    }
}

int importKeysCommand(const std::wstring& keysPath, const std::wstring& outPath) {
    HANDLE f = CreateFileW(keysPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return say(L"Cannot read " + keysPath), 2;
    std::string bytes;
    char buf[8192];
    DWORD got = 0;
    while (ReadFile(f, buf, sizeof(buf), &got, nullptr) && got) bytes.append(buf, got);
    CloseHandle(f);

    std::wstring conf;
    std::vector<std::wstring> notes;
    bool ok = importKeysJson(utf8ToWide(bytes.data(), bytes.size()), conf, notes);
    for (const std::wstring& n : notes) say(n);
    if (!ok) return 1;

    // An existing config is kept as a .bak, not overwritten.
    if (GetFileAttributesW(outPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
        std::wstring bak = outPath + L".bak";
        if (!MoveFileExW(outPath.c_str(), bak.c_str(), MOVEFILE_REPLACE_EXISTING))
            return say(L"Cannot back up " + outPath + L"; nothing was written."), 2;
        say(L"The existing " + outPath + L" was kept as " + bak);
    }
    std::string utf8;
    if (!conf.empty()) {
        int n = WideCharToMultiByte(CP_UTF8, 0, conf.data(), (int)conf.size(), nullptr, 0, nullptr, nullptr);
        utf8.resize(n);
        WideCharToMultiByte(CP_UTF8, 0, conf.data(), (int)conf.size(), utf8.data(), n, nullptr, nullptr);
    }
    HANDLE o = CreateFileW(outPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD written = 0;
    bool wrote = o != INVALID_HANDLE_VALUE && WriteFile(o, utf8.data(), (DWORD)utf8.size(), &written, nullptr) && written == utf8.size();
    if (o != INVALID_HANDLE_VALUE) CloseHandle(o);
    if (!wrote) return say(L"Cannot write " + outPath), 2;
    say(L"Wrote " + outPath);
    return 0;
}

// Messages posted to the engine thread.
enum : UINT { TM_CONFIG = WM_APP + 1, TM_APP, TM_PAUSE, TM_PROFILE, TM_CMD, TM_LAYERS, TM_QUIT, TM_REHOOK };
// Messages posted to the tray window.
enum : UINT { UM_TRAY = WM_APP + 20, UM_STATE, UM_RELOAD, UM_EXIT, UM_SHOW, UM_ADDON_LINE, UM_ADDON_EOF };

enum : UINT {
    ID_ENABLED = 1, ID_EDIT, ID_RELOAD, ID_PROBLEMS, ID_FOLDER, ID_AUTOSTART, ID_ADMIN, ID_EXIT, ID_OPEN, ID_DRIVER,
    ID_PROFILE = 100,
};

WinOutput g_out;
Executor g_exec(g_out);
Engine g_engine(g_out, g_exec);

HWND g_hwnd;
HHOOK g_hook;
DWORD g_engineTid;
HANDLE g_engineReady, g_wake;
std::atomic<bool> g_quit{false};
std::atomic<uint32_t> g_lastHookTick{0};  // GetTickCount() of the last hookProc call (watchdog)
std::atomic<bool> g_processInjected{false};
std::atomic<HWND> g_captureTarget{nullptr};  // set while the window is recording a key
std::atomic<unsigned> g_captureSeq{0};       // goes up each time a recording starts or is cancelled

// Live key view (app::live). The hook only writes atomics inside the Engine; the layer names
// are copied out by the engine thread, outside the hook, when the engine says they changed.
std::mutex g_layerLock;
std::vector<std::wstring> g_layerNames;  // guarded by g_layerLock
uint32_t g_layerNotified = 0;            // engine thread: last layer epoch the hook asked about
uint32_t g_layerPublished = 0;           // engine thread: last layer epoch copied to g_layerNames
std::wstring g_fgApp;                    // UI thread: the foreground program

// UI-thread state.
std::wstring g_exePath, g_confPath;
bool g_customConf = false;
bool g_trayOnly = false;
bool g_classic = false;   // use the classic window: --classic, or WebView2 did not start
bool g_devTools = false;
bool g_addon = false;     // --addon: headless, driven over stdin/stdout (ui/ADDON-PROTOCOL.md)
bool g_noHook = false;    // add-on mode with a standalone KeyForge running: serve requests, no hook
std::wstring g_dataDir, g_addonDir;
std::wstring g_pagePath;  // --page: show this file in the web window, not the built-in page
std::shared_ptr<const Config> g_cfg;
ULONGLONG g_confStamp = 0;
int g_reloadTries = 0;
bool g_paused = false;
int g_profile = 0;
HICON g_iconOn, g_iconOff;
NOTIFYICONDATAW g_nid{};
UINT g_taskbarCreated;

// ---------------------------------------------------------------- engine thread

// Recording a key for the window: the first non-modifier key pressed (or a modifier tapped
// on its own) is reported together with the modifiers held. Every key involved is hidden
// from the engine and from other programs until it has been released again.
bool captureKey(uint16_t vk, bool down) {
    static bool held[256];
    static bool left[256];  // still down from the recording before this one
    static int heldCount = 0;
    static uint8_t mods = 0;
    static unsigned seq = 0;
    HWND target = g_captureTarget.load(std::memory_order_relaxed);
    if (!target && heldCount == 0) return false;
    // A window that records again straight away does so while the keys of the last shortcut
    // are still down. Letting go of those is not a modifier tapped on its own.
    if (unsigned now = g_captureSeq.load(std::memory_order_relaxed); now != seq) {
        seq = now;
        memcpy(left, held, sizeof(left));
    }

    uint8_t cls = modClassOf(vk);
    if (down) {
        if (held[vk]) return true;
        if (!target) return false;
        held[vk] = true;
        ++heldCount;
        if (cls) {
            mods |= cls;
            return true;
        }
    } else {
        if (!held[vk]) return false;  // went down before recording started
        bool leftover = left[vk];
        held[vk] = left[vk] = false;
        --heldCount;
        if (cls) mods &= ~cls;
        if (!cls || !target || leftover) {
            if (heldCount == 0) mods = 0;
            return true;
        }
    }
    PostMessageW(target, gui::UM_CAPTURED, vk, mods);
    g_captureTarget = nullptr;
    return true;
}

void logLine(const std::wstring& text);

LRESULT CALLBACK hookProc(int code, WPARAM wp, LPARAM lp) {
    g_lastHookTick.store(GetTickCount(), std::memory_order_relaxed);
    if (code == HC_ACTION) {
        const KBDLLHOOKSTRUCT* k = (const KBDLLHOOKSTRUCT*)lp;
        bool injected = (k->flags & LLKHF_INJECTED) != 0;
        // Keys sent through the driver arrive looking like real hardware, so they are
        // recognised by the tag when it survives and by what was just sent otherwise.
        bool ours = k->dwExtraInfo == kInjectTag ||
                    (!injected && driverConsume(k->scanCode, (k->flags & LLKHF_EXTENDED) != 0, !(k->flags & LLKHF_UP)));
        if (!ours && (!injected || g_processInjected.load(std::memory_order_relaxed)) && k->vkCode < 256) {
            bool down = !(k->flags & LLKHF_UP);
            if (captureKey((uint16_t)k->vkCode, down)) return 1;
            bool swallow = g_engine.onKey((uint16_t)k->vkCode, down, nowUs());
            // A layer came on or went off: have the engine thread copy the names out. This is
            // one integer compare per key, and a thread message only when a layer changed.
            if (g_engine.layerEpoch() != g_layerNotified) {
                g_layerNotified = g_engine.layerEpoch();
                PostThreadMessageW(g_engineTid, TM_LAYERS, 0, 0);
            }
            if (swallow) return 1;
        }
    }
    return CallNextHookEx(g_hook, code, wp, lp);
}

// Copies the active layer names where the UI thread can read them, if they changed.
void publishLayers() {
    if (g_engine.layerEpoch() == g_layerPublished) return;
    g_layerPublished = g_layerNotified = g_engine.layerEpoch();
    std::vector<std::wstring> names = g_engine.activeLayers();
    std::lock_guard<std::mutex> lock(g_layerLock);
    g_layerNames = std::move(names);
}

void postState() { PostMessageW(g_hwnd, UM_STATE, g_engine.paused(), g_engine.profile()); }

// Engine thread only: the hook belongs to the thread that installed it. Keys held through the
// old hook are released first, so nothing stays logically down.
void rehook(const wchar_t* why) {
    if (g_noHook) return;
    g_engine.releaseAll();
    if (g_hook) UnhookWindowsHookEx(g_hook);  // fails harmlessly when Windows already removed it
    g_hook = SetWindowsHookExW(WH_KEYBOARD_LL, hookProc, GetModuleHandleW(nullptr), 0);
    g_lastHookTick.store(GetTickCount(), std::memory_order_relaxed);
    logLine(std::wstring(L"keyboard hook reinstalled (") + why + (g_hook ? L")" : L") FAILED"));
}

// Some keyboard key is down now or was pressed since the last call (mouse buttons skipped).
bool keyboardActive() {
    bool any = false;
    for (int vk = 0x08; vk <= 0xFE; ++vk)
        if (hookwatch::isKeyboardVk(vk) && GetAsyncKeyState(vk) != 0) any = true;  // read all: clears the "pressed" bits
    return any;
}

void hookWatchdog() {
    if (g_noHook) return;
    LASTINPUTINFO li{sizeof(li)};
    if (!GetLastInputInfo(&li)) return;
    DWORD now = GetTickCount();
    if ((uint32_t)(now - li.dwTime) > hookwatch::kQuietMs) return;  // cheap exit while idle
    if (hookwatch::hookLooksDead(now, li.dwTime, g_lastHookTick.load(std::memory_order_relaxed), keyboardActive()))
        rehook(L"watchdog");
}

bool handleEngineMessage(const MSG& msg) {
    switch (msg.message) {
        case TM_CONFIG: {
            auto* cfg = (std::shared_ptr<const Config>*)msg.lParam;
            g_processInjected = (*cfg)->processInjected;
            g_engine.setConfig(*cfg);
            delete cfg;
            postState();
            break;
        }
        case TM_APP: {
            auto* name = (std::wstring*)msg.lParam;
            g_engine.setApp(*name);
            delete name;
            break;
        }
        case TM_PAUSE: {
            bool was = g_engine.paused();
            g_engine.setPaused(msg.wParam == 2 ? !g_engine.paused() : msg.wParam != 0);
            if (was && !g_engine.paused()) rehook(L"unpause");
            postState();
            break;
        }
        case TM_REHOOK:
            rehook(msg.wParam == 1 ? L"resume" : msg.wParam == 2 ? L"session" : L"request");
            break;
        case TM_PROFILE:
            g_engine.setProfile((int)msg.wParam);
            postState();
            break;
        case TM_CMD:
            switch ((int)msg.wParam) {
                case CmdPause:
                    g_engine.setPaused(!g_engine.paused());
                    if (!g_engine.paused()) rehook(L"unpause");
                    postState();
                    break;
                case CmdProfile:
                    g_engine.setProfile((int)msg.lParam);
                    postState();
                    break;
                case CmdReload: PostMessageW(g_hwnd, UM_RELOAD, 0, 0); break;
                case CmdExit: PostMessageW(g_hwnd, UM_EXIT, 0, 0); break;
                case CmdTaskDone: g_engine.onTaskDone((uint32_t)msg.lParam); break;
            }
            break;
        case TM_LAYERS:
            publishLayers();
            break;
        case TM_QUIT:
            return false;
    }
    return true;
}

DWORD WINAPI engineThread(void*) {
    MSG msg;
    PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);  // creates the message queue
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    if (!g_noHook) g_hook = SetWindowsHookExW(WH_KEYBOARD_LL, hookProc, GetModuleHandleW(nullptr), 0);
    SetEvent(g_engineReady);

    // Hook calls arrive inside the wait/peek below. The wait also wakes for the engine's own
    // deadline (tap-or-hold and chord timeouts).
    bool running = g_hook != nullptr || g_noHook;
    g_lastHookTick.store(GetTickCount(), std::memory_order_relaxed);
    DWORD lastWatch = GetTickCount();
    while (running) {
        DWORD timeout = g_noHook ? INFINITE : hookwatch::kCheckEveryMs;
        if (int64_t d = g_engine.deadline()) {
            int64_t left = d - nowUs();
            DWORD t = left <= 0 ? 0 : (DWORD)((left + 999) / 1000);
            if (t < timeout) timeout = t;
        }
        MsgWaitForMultipleObjectsEx(0, nullptr, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.hwnd) DispatchMessageW(&msg);
            else if (!handleEngineMessage(msg)) running = false;
        }
        int64_t now = nowUs();
        if (g_engine.deadline() && now >= g_engine.deadline()) g_engine.onTimer(now);
        publishLayers();  // config, profile and pause changes, and timed layer holds
        if (running && GetTickCount() - lastWatch >= hookwatch::kCheckEveryMs) {
            lastWatch = GetTickCount();
            hookWatchdog();
        }
    }
    if (g_hook) UnhookWindowsHookEx(g_hook);
    g_engine.releaseAll();
    return 0;
}

// ---------------------------------------------------------------- worker thread

DWORD WINAPI workerThread(void*) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    while (!g_quit) {
        int64_t due = g_exec.nextDue();
        if (!due) {
            WaitForSingleObject(g_wake, INFINITE);
            continue;
        }
        int64_t left = due - nowUs();
        if (left > 1200) {
            // Sleep to within a millisecond of the deadline, then spin the remainder.
            WaitForSingleObject(g_wake, (DWORD)((left - 200) / 1000));
            continue;
        }
        while (nowUs() < due) YieldProcessor();
        g_exec.runDue(nowUs());
    }
    return 0;
}

// ---------------------------------------------------------------- tray icon

HICON makeIcon(bool active) {
    int s = GetSystemMetrics(SM_CXSMICON);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = s;
    bi.bmiHeader.biHeight = -s;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    DWORD* bits = nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP color = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void**)&bits, nullptr, 0);
    HBITMAP mask = CreateBitmap(s, s, 1, 1, nullptr);
    if (!color || !bits) {
        DeleteDC(dc);
        return LoadIconW(nullptr, IDI_APPLICATION);
    }
    HGDIOBJ oldBmp = SelectObject(dc, color);

    HBRUSH brush = CreateSolidBrush(active ? RGB(226, 88, 34) : RGB(128, 128, 128));
    HGDIOBJ oldBrush = SelectObject(dc, brush);
    HGDIOBJ oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
    RoundRect(dc, 0, 0, s + 1, s + 1, s / 3, s / 3);

    HFONT font = CreateFontW(-(s * 11 / 16), 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                             NONANTIALIASED_QUALITY, 0, L"Segoe UI");
    HGDIOBJ oldFont = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    RECT rc{0, 0, s, s};
    DrawTextW(dc, L"K", 1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    GdiFlush();

    // GDI leaves alpha at zero; make everything that was drawn opaque.
    for (int i = 0; i < s * s; ++i)
        if (bits[i] & 0x00FFFFFF) bits[i] |= 0xFF000000;

    SelectObject(dc, oldFont);
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldBmp);
    ICONINFO ii{TRUE, 0, 0, mask, color};
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(font);
    DeleteObject(brush);
    DeleteObject(color);
    DeleteObject(mask);
    DeleteDC(dc);
    return icon;
}

void updateTray() {
    if (g_addon) return;
    g_nid.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
    g_nid.hIcon = g_paused ? g_iconOff : g_iconOn;
    std::wstring tip = L"KeyForge";
    if (g_cfg && g_cfg->profiles.size() > 1 && g_profile < (int)g_cfg->profiles.size())
        tip += L" - " + g_cfg->profiles[g_profile];
    if (g_paused) tip += L" (paused)";
    wcsncpy_s(g_nid.szTip, tip.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &g_nid);
}

void balloon(const std::wstring& title, const std::wstring& text, bool warning) {
    if (g_addon) return;  // no tray; problems are in the state
    g_nid.uFlags = NIF_INFO;
    wcsncpy_s(g_nid.szInfoTitle, title.c_str(), _TRUNCATE);
    wcsncpy_s(g_nid.szInfo, text.c_str(), _TRUNCATE);
    g_nid.dwInfoFlags = warning ? NIIF_WARNING : NIIF_INFO;
    Shell_NotifyIconW(NIM_MODIFY, &g_nid);
}

void addTray() {
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = g_hwnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
    g_nid.uCallbackMessage = UM_TRAY;
    g_nid.hIcon = g_iconOn;
    wcscpy_s(g_nid.szTip, L"KeyForge");
    Shell_NotifyIconW(NIM_ADD, &g_nid);
    updateTray();
}

// ---------------------------------------------------------------- config

ULONGLONG fileStamp(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &d)) return 0;
    return ((ULONGLONG)d.ftLastWriteTime.dwHighDateTime << 32 | d.ftLastWriteTime.dwLowDateTime) ^
           ((ULONGLONG)d.nFileSizeLow << 40);
}

bool loadConfig(bool announce) {
    ULONGLONG stamp = fileStamp(g_confPath);
    std::shared_ptr<Config> cfg = loadConfigFile(g_confPath);
    if (!cfg) return false;
    g_confStamp = stamp;
    g_cfg = cfg;
    g_out.useDriver = cfg->useDriver;
    PostThreadMessageW(g_engineTid, TM_CONFIG, 0, (LPARAM) new std::shared_ptr<const Config>(cfg));
    ui::refresh();

    if (!cfg->errors.empty()) {
        std::wstring text = cfg->errors[0];
        if (cfg->errors.size() > 1) text += L"\n(+" + std::to_wstring(cfg->errors.size() - 1) + L" more - see the tray menu)";
        balloon(L"KeyForge: problem in keyforge.conf", text, true);
    } else if (announce && cfg->notifications) {
        balloon(L"KeyForge", L"Config reloaded - " + std::to_wstring(cfg->rules.size()) + L" rules active.", false);
    }
    return true;
}


// ---------------------------------------------------------------- system integration

std::wstring restartArgs() {
    std::wstring args = L"--restart";
    if (g_trayOnly) args += L" --tray";
    if (g_classic) args += L" --classic";
    if (g_devTools) args += L" --devtools";
    if (!g_pagePath.empty()) args += L" --page \"" + g_pagePath + L"\"";
    if (g_customConf) args += L" --config \"" + g_confPath + L"\"";
    return args;
}

void reportForegroundApp() {
    g_fgApp = app::exeNameOf(GetForegroundWindow());
    PostThreadMessageW(g_engineTid, TM_APP, 0, (LPARAM) new std::wstring(g_fgApp));
}

void CALLBACK foregroundChanged(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD) { reportForegroundApp(); }

// ---------------------------------------------------------------- add-on mode

std::unique_ptr<addon::Core> g_core;
std::mutex g_outLock;
HANDLE g_stdout;
std::wstring g_logPath;
std::atomic<bool> g_stdinClosed{false};

void logLine(const std::wstring& text) {
    if (g_logPath.empty()) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t stamp[40];
    swprintf_s(stamp, L"%04d-%02d-%02d %02d:%02d:%02d ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    std::wstring line = stamp + text + L"\r\n";
    int n = WideCharToMultiByte(CP_UTF8, 0, line.data(), (int)line.size(), nullptr, 0, nullptr, nullptr);
    std::string u(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, line.data(), (int)line.size(), u.data(), n, nullptr, nullptr);
    HANDLE f = CreateFileW(g_logPath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD w;
    WriteFile(f, u.data(), (DWORD)u.size(), &w, nullptr);
    CloseHandle(f);
}

// The only writer to stdout: lines are queued here and a writer thread writes them, so a host
// that is slow to read can never block the UI thread (and EOF on stdin still ends the process).
std::mutex g_outQueueLock;
std::vector<std::string> g_outQueue;
HANDLE g_outWake;

void writeLine(const std::wstring& line) {
    if (line.empty() || g_stdinClosed) return;
    int n = WideCharToMultiByte(CP_UTF8, 0, line.data(), (int)line.size(), nullptr, 0, nullptr, nullptr);
    std::string u(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, line.data(), (int)line.size(), u.data(), n, nullptr, nullptr);
    u += '\n';
    {
        std::lock_guard<std::mutex> lock(g_outQueueLock);
        g_outQueue.push_back(std::move(u));
    }
    SetEvent(g_outWake);
}

DWORD WINAPI stdoutThread(void*) {
    for (;;) {
        WaitForSingleObject(g_outWake, INFINITE);
        for (;;) {
            std::string u;
            {
                std::lock_guard<std::mutex> lock(g_outQueueLock);
                if (g_outQueue.empty()) break;
                u = std::move(g_outQueue.front());
                g_outQueue.erase(g_outQueue.begin());
            }
            if (!g_stdout || g_stdout == INVALID_HANDLE_VALUE) continue;
            const char* p = u.data();
            size_t left = u.size();
            while (left) {
                DWORD w = 0;
                if (!WriteFile(g_stdout, p, (DWORD)left, &w, nullptr) || !w) break;
                p += w, left -= w;
            }
        }
    }
}

std::wstring pickFileDialog(bool keysJson) {
    wchar_t path[MAX_PATH * 2] = L"";
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = keysJson ? L"Keyboard Mapper settings\0keys.json;*.json\0All files\0*.*\0"
                               : L"Programs\0*.exe;*.bat;*.cmd;*.lnk\0All files\0*.*\0";
    ofn.lpstrTitle = keysJson ? L"Choose the Keyboard Mapper keys.json to import" : nullptr;
    ofn.lpstrFile = path;
    ofn.nMaxFile = ARRAYSIZE(path);
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) path[0] = 0;
    return path;
}

struct ShellHost : addon::Host {
    std::wstring confPath() override { return g_confPath; }
    std::shared_ptr<const Config> config() override { return g_cfg; }
    bool paused() override { return g_paused; }
    int profile() override { return g_profile; }
    bool elevated() override { return app::elevated(); }
    bool autostart() override { return false; }  // not offered inside Audio Chill
    int driver() override { return (int)app::driverState(); }
    std::vector<std::wstring> runningApps() override { return app::runningApps(); }
    app::Live live() override { return app::live(); }
    bool reload() override { return loadConfig(false); }
    void togglePause() override { app::togglePause(); }
    void setProfile(int i) override { app::setProfile(i); }
    void setAutostart(bool) override {}
    void installDriver() override { app::installDriver(nullptr); }
    void capture(bool on) override { app::capture(on ? g_hwnd : nullptr); }
    void watchTimer(bool on) override {
        if (on) SetTimer(g_hwnd, 2, 100, nullptr);
        else KillTimer(g_hwnd, 2);
    }
    void editFile() override { app::editFile(); }
    void openFolder() override { app::openFolder(); }
    std::wstring pickFile(bool keysJson) override { return pickFileDialog(keysJson); }
} g_shellHost;

// Reads JSON lines from stdin and hands each to the UI thread. EOF means Audio Chill is gone.
DWORD WINAPI stdinThread(void*) {
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    std::string buf;
    char chunk[8192];
    DWORD got = 0;
    while (in && in != INVALID_HANDLE_VALUE && ReadFile(in, chunk, sizeof(chunk), &got, nullptr) && got) {
        buf.append(chunk, got);
        size_t nl;
        while ((nl = buf.find('\n')) != std::string::npos) {
            std::string line = buf.substr(0, nl);
            buf.erase(0, nl + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty()) continue;
            PostMessageW(g_hwnd, UM_ADDON_LINE, 0, (LPARAM) new std::string(std::move(line)));
        }
    }
    g_stdinClosed = true;
    PostMessageW(g_hwnd, UM_ADDON_EOF, 0, 0);
    return 0;
}

// ---------------------------------------------------------------- tray window

void showMenu() {
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, ID_OPEN, L"Open KeyForge");
    SetMenuDefaultItem(menu, ID_OPEN, FALSE);
    AppendMenuW(menu, MF_STRING | (g_paused ? 0 : MF_CHECKED), ID_ENABLED, L"Enabled");
    if (g_cfg && g_cfg->profiles.size() > 1) {
        HMENU profiles = CreatePopupMenu();
        for (size_t i = 0; i < g_cfg->profiles.size(); ++i)
            AppendMenuW(profiles, MF_STRING | ((int)i == g_profile ? MF_CHECKED : 0), ID_PROFILE + (UINT)i,
                        g_cfg->profiles[i].c_str());
        AppendMenuW(menu, MF_POPUP, (UINT_PTR)profiles, L"Profile");
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_EDIT, L"Edit config file");
    AppendMenuW(menu, MF_STRING, ID_RELOAD, L"Reload config");
    if (g_cfg && !g_cfg->errors.empty()) {
        std::wstring label = L"Show config problems (" + std::to_wstring(g_cfg->errors.size()) + L")";
        AppendMenuW(menu, MF_STRING, ID_PROBLEMS, label.c_str());
    }
    AppendMenuW(menu, MF_STRING, ID_FOLDER, L"Open folder");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (app::autostart() ? MF_CHECKED : 0), ID_AUTOSTART, L"Start with Windows");
    if (!app::elevated()) AppendMenuW(menu, MF_STRING, ID_ADMIN, L"Restart as administrator");
    if (app::driverState() == app::DriverMissing) AppendMenuW(menu, MF_STRING, ID_DRIVER, L"Install game driver...");
    if (app::driverState() == app::DriverOn) AppendMenuW(menu, MF_STRING, ID_DRIVER, L"Remove game driver...");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_EXIT, L"Exit");

    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(g_hwnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_hwnd, nullptr);
    PostMessageW(g_hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

void onCommand(UINT id) {
    if (id >= ID_PROFILE) {
        PostThreadMessageW(g_engineTid, TM_PROFILE, id - ID_PROFILE, 0);
        return;
    }
    switch (id) {
        case ID_OPEN: ui::show(); break;
        case ID_ENABLED: app::togglePause(); break;
        case ID_EDIT: app::editFile(); break;
        case ID_RELOAD:
            if (!loadConfig(true)) balloon(L"KeyForge", L"Could not read keyforge.conf.", true);
            break;
        case ID_PROBLEMS: app::showProblems(g_hwnd); break;
        case ID_FOLDER: app::openFolder(); break;
        case ID_AUTOSTART:
            app::setAutostart(!app::autostart());
            ui::refresh();
            break;
        case ID_ADMIN: app::restartAsAdmin(); break;
        case ID_DRIVER: app::installDriver(g_hwnd); break;
        case ID_EXIT: DestroyWindow(g_hwnd); break;
    }
}

LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case UM_TRAY:
            if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU) showMenu();
            else if (LOWORD(lp) == WM_LBUTTONUP) ui::show();
            return 0;
        case UM_SHOW:
            ui::show();
            return 0;
        case UM_STATE: {
            bool profileChanged = g_profile != (int)lp;
            g_paused = wp != 0;
            g_profile = (int)lp;
            updateTray();
            ui::refresh();
            if (profileChanged && g_cfg && g_cfg->notifications && g_profile < (int)g_cfg->profiles.size())
                balloon(L"KeyForge", L"Profile: " + g_cfg->profiles[g_profile], false);
            return 0;
        }
        case UM_RELOAD:
            loadConfig(true);
            return 0;
        case UM_ADDON_LINE: {
            std::unique_ptr<std::string> line((std::string*)lp);
            if (g_core) {
                writeLine(g_core->handle(utf8ToWide(line->data(), line->size())));
                g_core->afterReply();
            }
            return 0;
        }
        case UM_ADDON_EOF:
            logLine(L"stdin closed, exiting");
            DestroyWindow(hwnd);
            return 0;
        case gui::UM_CAPTURED:
            if (g_core) g_core->onCaptured((uint16_t)wp, (uint8_t)lp);
            return 0;
        case UM_EXIT:
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_COMMAND:
            onCommand(LOWORD(wp));
            return 0;
        case WM_TIMER:
            if (wp == 2) {
                if (g_core) g_core->tick();
                return 0;
            }
            // The config file changed on disk. Editors often write in several steps, so the
            // read is retried a few times before giving up.
            KillTimer(hwnd, 1);
            if (fileStamp(g_confPath) != g_confStamp) {
                if (loadConfig(true)) g_reloadTries = 0;
                else if (++g_reloadTries < 10) SetTimer(hwnd, 1, 200, nullptr);
            }
            return 0;
        // Resume from sleep/hibernate and unlock/logon: the hook may have been dropped while the
        // machine was busy, so the engine thread installs it again. (g_hwnd is a hidden top-level
        // window, not HWND_MESSAGE, so power broadcasts reach it.)
        case WM_POWERBROADCAST:
            if (wp == PBT_APMRESUMEAUTOMATIC || wp == PBT_APMRESUMESUSPEND) PostThreadMessageW(g_engineTid, TM_REHOOK, 1, 0);
            return TRUE;
        case WM_WTSSESSION_CHANGE:
            if (wp == WTS_SESSION_UNLOCK || wp == WTS_CONSOLE_CONNECT || wp == WTS_SESSION_LOGON)
                PostThreadMessageW(g_engineTid, TM_REHOOK, 2, 0);
            return 0;
        case WM_DESTROY:
            WTSUnRegisterSessionNotification(hwnd);
            if (!g_addon) Shell_NotifyIconW(NIM_DELETE, &g_nid);
            PostQuitMessage(0);
            return 0;
    }
    if (msg == g_taskbarCreated && g_taskbarCreated) {
        addTray();  // Explorer restarted and forgot the icon
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// Audio Chill's Keyboard Mapper add-on (the one KeyForge replaces) kept keys.json in this same
// folder. The first time KeyForge runs as that add-on, with no keyforge.conf yet, the old mappings
// are converted so nothing a user set up is lost. keys.json stays where it is as a backup.
bool migrateKeysJson() {
    if (!g_addon) return false;
    std::wstring keys = g_dataDir + L"\\keys.json";
    HANDLE f = CreateFileW(keys.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    std::string bytes;
    char buf[8192];
    DWORD got = 0;
    while (ReadFile(f, buf, sizeof(buf), &got, nullptr) && got) bytes.append(buf, got);
    CloseHandle(f);
    std::wstring text = utf8ToWide(bytes.data(), bytes.size());
    if (!text.empty() && text[0] == 0xFEFF) text.erase(0, 1);
    std::wstring conf;
    std::vector<std::wstring> notes;
    if (!importKeysJson(text, conf, notes) || conf.empty()) {
        logLine(L"keys.json could not be converted; starting with the default rules");
        return false;
    }
    int n = WideCharToMultiByte(CP_UTF8, 0, conf.data(), (int)conf.size(), nullptr, 0, nullptr, nullptr);
    std::string utf8(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, conf.data(), (int)conf.size(), utf8.data(), n, nullptr, nullptr);
    HANDLE o = CreateFileW(g_confPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (o == INVALID_HANDLE_VALUE) return false;
    DWORD written;
    WriteFile(o, utf8.data(), (DWORD)utf8.size(), &written, nullptr);
    CloseHandle(o);
    logLine(L"Your key mappings moved from the Keyboard Mapper: " + (notes.empty() ? std::wstring() : notes.back()));
    return true;
}

void writeDefaultConfig() {
    if (migrateKeysJson()) return;  // only ever when keyforge.conf does not exist yet (CREATE_NEW)
    HANDLE f = CreateFileW(g_confPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD written;
    WriteFile(f, kDefaultConfig, (DWORD)(sizeof(kDefaultConfig) - 1), &written, nullptr);
    CloseHandle(f);
}

}  // namespace

namespace app {

const std::wstring& confPath() { return g_confPath; }
std::shared_ptr<const Config> config() { return g_cfg; }
bool paused() { return g_paused; }
int profile() { return g_profile; }
HICON icon() { return g_iconOn; }

Live live() {
    Live l;
    l.seen = g_engine.seen();  // first: the held keys read next are at least this recent
    l.remapped = g_engine.remapped();
    l.held = g_engine.heldKeys().list();
    {
        std::lock_guard<std::mutex> lock(g_layerLock);
        l.layers = g_layerNames;
    }
    l.app = g_fgApp;
    return l;
}

bool reload(bool announce) { return loadConfig(announce); }
void togglePause() { PostThreadMessageW(g_engineTid, TM_PAUSE, 2, 0); }
void setProfile(int index) { PostThreadMessageW(g_engineTid, TM_PROFILE, (WPARAM)index, 0); }
void capture(HWND target) {
    ++g_captureSeq;
    g_captureTarget = target;
}
void notify(const std::wstring& text) { balloon(L"KeyForge", text, false); }
bool devTools() { return g_devTools; }
const std::wstring& pagePath() { return g_pagePath; }
void quit() { DestroyWindow(g_hwnd); }

bool autostart() {
    return RegGetValueW(HKEY_CURRENT_USER, kRunKey, L"KeyForge", RRF_RT_REG_SZ, nullptr, nullptr, nullptr) ==
           ERROR_SUCCESS;
}

void setAutostart(bool on) {
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) return;
    if (on) {
        std::wstring cmd = L"\"" + g_exePath + L"\" --tray";
        RegSetValueExW(key, L"KeyForge", 0, REG_SZ, (const BYTE*)cmd.c_str(), (DWORD)((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(key, L"KeyForge");
    }
    RegCloseKey(key);
}

bool elevated() {
    HANDLE token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION e{};
    DWORD size = 0;
    BOOL ok = GetTokenInformation(token, TokenElevation, &e, sizeof(e), &size);
    CloseHandle(token);
    return ok && e.TokenIsElevated;
}

void restartAsAdmin() {
    if ((INT_PTR)ShellExecuteW(nullptr, L"runas", g_exePath.c_str(), restartArgs().c_str(), nullptr, SW_SHOWNORMAL) > 32)
        DestroyWindow(g_hwnd);
}

DriverState driverState() {
    if (driverReady()) return DriverOn;
    std::wstring installer = g_exePath.substr(0, g_exePath.find_last_of(L'\\') + 1) + L"install-interception.exe";
    return GetFileAttributesW(installer.c_str()) != INVALID_FILE_ATTRIBUTES ? DriverMissing : DriverUnavailable;
}

// Installs or removes the Interception driver with its own installer, which needs
// administrator rights and a restart of the PC to take effect.
void installDriver(HWND owner) {
    bool remove = driverReady();
    const wchar_t* question =
        remove ? L"Remove the game driver?\n\nKeyForge goes back to standard mode after the PC restarts."
               : L"Install the game driver?\n\n"
                 L"It makes the keys KeyForge sends look like they come from a real keyboard, for games "
                 L"that ignore generated keys.\n\n"
                 L"- It is a keyboard driver (Interception) and needs administrator rights.\n"
                 L"- The PC must be restarted before it works.\n"
                 L"- Games with strict anti-cheat may refuse to run, or ban, while it is installed.";
    if (MessageBoxW(owner, question, L"KeyForge", MB_YESNO | MB_ICONQUESTION) != IDYES) return;

    std::wstring dir = g_exePath.substr(0, g_exePath.find_last_of(L'\\') + 1);
    std::wstring installer = dir + L"install-interception.exe";
    SHELLEXECUTEINFOW sei{sizeof(sei)};
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.hwnd = owner;
    sei.lpVerb = L"runas";
    sei.lpFile = installer.c_str();
    sei.lpParameters = remove ? L"/uninstall" : L"/install";
    sei.lpDirectory = dir.c_str();
    sei.nShow = SW_HIDE;
    if (!ShellExecuteExW(&sei) || !sei.hProcess) {
        MessageBoxW(owner, L"The driver installer did not start.", L"KeyForge", MB_OK | MB_ICONWARNING);
        return;
    }
    WaitForSingleObject(sei.hProcess, 60000);
    CloseHandle(sei.hProcess);
    // The installer puts its filter driver in System32\drivers as keyboard.sys.
    wchar_t sys[MAX_PATH];
    GetSystemDirectoryW(sys, ARRAYSIZE(sys));
    bool present = GetFileAttributesW((std::wstring(sys) + L"\\drivers\\keyboard.sys").c_str()) != INVALID_FILE_ATTRIBUTES;
    if (present == remove)
        MessageBoxW(owner, L"The driver installer reported a problem. Nothing was changed.", L"KeyForge", MB_OK | MB_ICONWARNING);
    else
        MessageBoxW(owner, L"Done. Restart the PC, then start KeyForge again.", L"KeyForge", MB_OK | MB_ICONINFORMATION);
}

void editFile() {
    ShellExecuteW(nullptr, nullptr, L"notepad.exe", (L"\"" + g_confPath + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
}

void openFolder() {
    ShellExecuteW(nullptr, L"open", g_confPath.substr(0, g_confPath.find_last_of(L'\\')).c_str(), nullptr, nullptr,
                  SW_SHOWNORMAL);
}

void showProblems(HWND owner) {
    if (!g_cfg) return;
    std::wstring text;
    for (const std::wstring& e : g_cfg->errors) text += e + L"\n";
    MessageBoxW(owner, text.c_str(), L"KeyForge - problems in keyforge.conf", MB_OK | MB_ICONWARNING);
}

std::wstring exeNameOf(HWND window) {
    std::wstring name;
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (HANDLE proc = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr) {
        wchar_t path[MAX_PATH * 2];
        DWORD len = ARRAYSIZE(path);
        if (QueryFullProcessImageNameW(proc, 0, path, &len)) {
            name = path;
            size_t slash = name.find_last_of(L"\\/");
            if (slash != std::wstring::npos) name = name.substr(slash + 1);
            CharLowerBuffW(name.data(), (DWORD)name.size());
        }
        CloseHandle(proc);
    }
    return name;
}

std::vector<std::wstring> runningApps() {
    std::vector<std::wstring> names;
    EnumWindows(
        [](HWND w, LPARAM lp) -> BOOL {
            if (!IsWindowVisible(w) || GetWindow(w, GW_OWNER) || GetWindowTextLengthW(w) == 0) return TRUE;
            if (GetWindowLongW(w, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return TRUE;
            std::wstring exe = exeNameOf(w);
            if (!exe.empty() && exe != L"keyforge.exe") ((std::vector<std::wstring>*)lp)->push_back(std::move(exe));
            return TRUE;
        },
        (LPARAM)&names);
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    return names;
}

}  // namespace app

namespace ui {

void show() {
    if (!g_classic && !webui::show()) g_classic = true;
    if (g_classic) gui::show();
}

// Only one of the two has a window; the other ignores the call.
void refresh() {
    if (g_core) g_core->refresh();
    webui::refresh();
    gui::refresh();
}

bool translate(MSG* msg) { return gui::translate(msg); }

void useClassic() {
    g_classic = true;
    gui::show();
}

}  // namespace ui

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    wchar_t exe[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, exe, ARRAYSIZE(exe));
    g_exePath = exe;
    g_confPath = g_exePath.substr(0, g_exePath.find_last_of(L'\\') + 1) + L"keyforge.conf";

    bool restart = false, trayOnly = false, noElevate = false;
    int argc = 0;
    if (LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
        // Command-line conversion mode: no hook, tray or single-instance setup.
        for (int i = 1; i < argc; ++i) {
            if (wcscmp(argv[i], L"--import-keys")) continue;
            if (i + 1 >= argc) {
                say(L"Usage: KeyForge.exe --import-keys <keys.json> [--config <out>]");
                return 2;
            }
            std::wstring keysPath = argv[i + 1], outPath = g_confPath;
            for (int j = 1; j + 1 < argc; ++j)
                if (!wcscmp(argv[j], L"--config")) outPath = argv[j + 1];
            LocalFree(argv);
            return importKeysCommand(keysPath, outPath);
        }
        for (int i = 1; i < argc; ++i) {
            if (!wcscmp(argv[i], L"--restart")) restart = true;
            else if (!wcscmp(argv[i], L"--no-elevate")) noElevate = true;  // tests, or by choice
            else if (!wcscmp(argv[i], L"--tray")) trayOnly = true;  // started with Windows: stay out of the way
            else if (!wcscmp(argv[i], L"--classic")) g_classic = true;  // the Win32 window, not the web one
            else if (!wcscmp(argv[i], L"--devtools")) g_devTools = true;  // F12 and Inspect in the web window
            else if (!wcscmp(argv[i], L"--page") && i + 1 < argc) g_pagePath = argv[++i];  // for working on the page
            else if (!wcscmp(argv[i], L"--addon")) g_addon = true;
            else if (!wcscmp(argv[i], L"--data-dir") && i + 1 < argc) g_dataDir = argv[++i];
            else if (!wcscmp(argv[i], L"--addon-dir") && i + 1 < argc) g_addonDir = argv[++i];
            else if (!wcscmp(argv[i], L"--config") && i + 1 < argc) g_confPath = argv[++i], g_customConf = true;
        }
        LocalFree(argv);
    }

    // One instance only. After "Restart as administrator" the old instance needs a moment
    // to let go of the mutex.
    HANDLE mutex = nullptr;
    bool alreadyRunning = true;
    auto takeMutex = [&](int tries) {
        for (int i = 0; alreadyRunning && i < tries; ++i) {
            if (i) Sleep(100);
            SetLastError(0);
            mutex = CreateMutexW(nullptr, TRUE, kMutexName);
            // A mutex owned by an elevated KeyForge cannot even be opened from here.
            alreadyRunning = GetLastError() == ERROR_ALREADY_EXISTS || (!mutex && GetLastError() == ERROR_ACCESS_DENIED);
            if (alreadyRunning && mutex) CloseHandle(mutex);
        }
    };
    if (g_addon) {
        noElevate = true;
        if (g_dataDir.empty()) g_dataDir = g_exePath.substr(0, g_exePath.find_last_of(L'\\'));
        while (g_dataDir.size() > 3 && g_dataDir.back() == L'\\') g_dataDir.pop_back();
        CreateDirectoryW(g_dataDir.c_str(), nullptr);
        CreateDirectoryW((g_dataDir + L"\\logs").c_str(), nullptr);
        g_confPath = g_dataDir + L"\\keyforge.conf";
        g_customConf = true;
        g_logPath = g_dataDir + L"\\logs\\addon-keyboard.log";
        g_stdout = GetStdHandle(STD_OUTPUT_HANDLE);
        g_outWake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        CreateThread(nullptr, 0, stdoutThread, nullptr, 0, nullptr);
        logLine(L"add-on starting, data dir " + g_dataDir);
        // A standalone KeyForge owns the keyboard hook: do not fight it.
        SetLastError(0);
        HANDLE other = OpenMutexW(SYNCHRONIZE, FALSE, kMutexName);
        if (other || GetLastError() == ERROR_ACCESS_DENIED) {
            if (other) CloseHandle(other);
            g_noHook = true;
        }
        mutex = CreateMutexW(nullptr, TRUE, kAddonMutexName);
        if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
            logLine(L"another add-on instance is running");
            return 0;
        }
        alreadyRunning = false;
    }

    if (!g_addon) takeMutex(restart ? 50 : 1);
    if (alreadyRunning) {
        // Starting KeyForge again just brings the running one's window up.
        if (HWND running = FindWindowW(kWindowClass, nullptr)) PostMessageW(running, UM_SHOW, 0, 0);
        return 0;
    }

    // Games that run as administrator hide their keystrokes from ordinary programs, so
    // KeyForge asks for administrator rights itself. Declining the prompt still starts it,
    // without them.
    g_trayOnly = trayOnly;
    if (!noElevate && !app::elevated()) {
        ReleaseMutex(mutex);
        CloseHandle(mutex);
        if ((INT_PTR)ShellExecuteW(nullptr, L"runas", g_exePath.c_str(), restartArgs().c_str(), nullptr, SW_SHOWNORMAL) > 32)
            return 0;
        alreadyRunning = true;
        takeMutex(1);
        if (alreadyRunning) return 0;
    }

    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    timeBeginPeriod(1);  // millisecond-accurate waits for macros and tap/hold timing
    if (!g_customConf || g_addon) writeDefaultConfig();
    driverStart(g_exePath.substr(0, g_exePath.find_last_of(L'\\') + 1) + L"interception.dll");

    WNDCLASSW wc{};
    wc.lpfnWndProc = wndProc;
    wc.hInstance = inst;
    wc.lpszClassName = kWindowClass;
    RegisterClassW(&wc);
    g_hwnd = CreateWindowExW(0, kWindowClass, L"KeyForge", 0, 0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    WTSRegisterSessionNotification(g_hwnd, NOTIFY_FOR_THIS_SESSION);
    // Lets a second, non-elevated launch ask this (elevated) one to show its window.
    ChangeWindowMessageFilterEx(g_hwnd, UM_SHOW, MSGFLT_ALLOW, nullptr);
    g_iconOn = makeIcon(true);
    g_iconOff = makeIcon(false);
    if (!g_addon) addTray();

    g_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_engineReady = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_exec.onQueued = [] { SetEvent(g_wake); };
    HANDLE engine = CreateThread(nullptr, 0, engineThread, nullptr, CREATE_SUSPENDED, &g_engineTid);
    g_out.cmdThread = g_engineTid;
    g_out.cmdMessage = TM_CMD;
    ResumeThread(engine);
    WaitForSingleObject(g_engineReady, INFINITE);
    HANDLE worker = CreateThread(nullptr, 0, workerThread, nullptr, 0, nullptr);

    if (g_addon) {
        g_core = std::make_unique<addon::Core>(g_shellHost, writeLine);
        if (g_noHook) {
            logLine(L"standalone KeyForge is running; no hook installed");
            g_core->toast(L"Close the standalone KeyForge first", true);
        } else if (!g_hook) {
            g_core->toast(L"Windows refused the keyboard hook", true);
        }
        if (!loadConfig(false)) logLine(L"could not read keyforge.conf");
    } else if (!g_hook) {
        MessageBoxW(nullptr, L"Windows refused the keyboard hook, so KeyForge cannot run.", L"KeyForge", MB_OK | MB_ICONERROR);
    } else if (!loadConfig(false)) {
        balloon(L"KeyForge", L"Could not read keyforge.conf.", true);
    }
    reportForegroundApp();
    if (g_hook && !trayOnly && !g_addon) ui::show();
    HWINEVENTHOOK winEvent = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, foregroundChanged, 0, 0,
                                             WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);

    std::wstring dir = g_confPath.substr(0, g_confPath.find_last_of(L'\\'));
    HANDLE watch = FindFirstChangeNotificationW(dir.c_str(), FALSE,
                                                FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_SIZE);
    DWORD handles = watch != INVALID_HANDLE_VALUE ? 1 : 0;

    HANDLE reader = nullptr;
    if (g_addon) reader = CreateThread(nullptr, 0, stdinThread, nullptr, 0, nullptr);
    bool running = g_hook != nullptr || g_addon;
    while (running) {
        DWORD r = MsgWaitForMultipleObjects(handles, &watch, FALSE, INFINITE, QS_ALLINPUT);
        if (handles && r == WAIT_OBJECT_0) {
            FindNextChangeNotification(watch);
            SetTimer(g_hwnd, 1, 150, nullptr);
            continue;
        }
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) running = false;
            if (ui::translate(&msg)) continue;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    webui::close();
    if (winEvent) UnhookWinEvent(winEvent);
    if (handles) FindCloseChangeNotification(watch);
    PostThreadMessageW(g_engineTid, TM_QUIT, 0, 0);
    WaitForSingleObject(engine, 2000);
    g_quit = true;
    SetEvent(g_wake);
    WaitForSingleObject(worker, 2000);
    if (IsWindow(g_hwnd)) DestroyWindow(g_hwnd);
    g_core.reset();
    driverStop();
    timeEndPeriod(1);
    if (g_addon) logLine(L"add-on stopped");
    if (reader) TerminateThread(reader, 0);
    ReleaseMutex(mutex);
    CloseHandle(mutex);
    return 0;
}
