// The KeyForge window as a web page: ui/index.html, built into the exe, shown in a WebView2
// control. This file is the host half of the message contract in ui/BRIDGE.md. Like the
// classic window, everything it does ends up as a one-line change to keyforge.conf.
//
// The browser only exists while the window is open. Closing the window to the tray lets go
// of it, so KeyForge is back to its usual couple of megabytes while it just remaps keys.
#include <windows.h>

#include <commdlg.h>
#include <dwmapi.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wrl.h>

#include <algorithm>
#include <cwctype>
#include <memory>
#include <string>
#include <vector>

#include "WebView2.h"

#include "app.h"
#include "confdoc.h"
#include "importkeys.h"
#include "json.h"
#include "keys.h"

using namespace kf;
using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

namespace {

const wchar_t kClass[] = L"KeyForgeWebWindow";
// The page is served from memory under this made-up address, which gives it a normal
// https origin. Nothing is ever fetched from the network for it.
const wchar_t kOrigin[] = L"https://keyforge.invalid/";
const wchar_t kPageUrl[] = L"https://keyforge.invalid/index.html";
const int kPageResource = 1;  // RCDATA id of ui/index.html, see src/keyforge.rc

// Shown when the exe was built without ui/index.html.
const char kPlaceholder[] =
    "<!doctype html><meta charset=utf-8><title>KeyForge</title>"
    "<body style=\"margin:0;height:100vh;display:grid;place-items:center;background:#15161a;color:#d6d8de;"
    "font:15px 'Segoe UI',sans-serif;text-align:center\"><div><h2>KeyForge</h2>"
    "<p>This build has no window page (ui/index.html was missing when it was built).</p>"
    "<p>Start KeyForge with <b>--classic</b> for the classic window.</p><p id=n></p></div><script>"
    "chrome.webview.addEventListener('message',e=>{if(e.data.type==='state')"
    "n.textContent=e.data.rules.length+' rules in keyforge.conf'});"
    "chrome.webview.postMessage(JSON.stringify({cmd:'ready'}))</script>";

enum : UINT { UM_MESSAGE = WM_APP + 70, UM_FAILED };
enum : UINT_PTR { kStartTimer = 1, kWatchTimer };
const UINT kWatchMs = 100;  // the live key view is sent at most this often

HWND g_wnd;
int g_generation = 0;  // goes up whenever the window goes away; late callbacks compare it
ComPtr<ICoreWebView2Environment> g_env;
ComPtr<ICoreWebView2Controller> g_ctl;
ComPtr<ICoreWebView2> g_view;
bool g_loaded = false;     // the page has been loaded, so the window can appear
bool g_pageReady = false;  // the page has said "ready" and is listening
bool g_wantShow = false;
bool g_dark = false;
bool g_toldTray = false;
bool g_haveSpot = false;   // where the window was when it was last closed
WINDOWPLACEMENT g_spot{sizeof(g_spot)};

ConfDoc g_doc;
std::vector<DocRule> g_rules;  // as last sent to the page; a rule's id is its line
std::wstring g_lastState;
bool g_watching = false;       // the page asked for `keys` messages (watchKeys); the timer runs only then
std::wstring g_lastKeys;       // the last `keys` message sent
bool g_stateOwed = false;      // a command promised a `state` that an engine reply will trigger
bool g_quiet = false;          // inside a command, which sends its own `state` at the end

const wchar_t kStale[] = L"That rule has changed in keyforge.conf since the list was shown. Try again.";
const wchar_t kNoSave[] = L"Could not save keyforge.conf. Is the file read-only or open in another program?";

int S(int v) { return MulDiv(v, (int)GetDpiForSystem(), 96); }

// ---------------------------------------------------------------- host to page

void post(const JsonWriter& w) {
    if (g_view && g_pageReady) g_view->PostWebMessageAsJson(w.text().c_str());
}

void toast(const std::wstring& text, bool warn) {
    JsonWriter w;
    w.beginObject().str(L"type", L"toast").str(L"text", text).str(L"kind", warn ? L"warn" : L"info").endObject();
    post(w);
}

void list(JsonWriter& w, const wchar_t* key, const std::vector<std::wstring>& items) {
    w.beginArray(key);
    for (const std::wstring& s : items) w.str(nullptr, s);
    w.endArray();
}

// Reads keyforge.conf again and sends the whole picture. Unless `force`, nothing is sent
// when nothing the page can see has changed.
void sendState(bool force) {
    if (!g_view || !g_pageReady) return;
    static const Config defaults;
    auto loaded = app::config();
    const Config& cfg = loaded ? *loaded : defaults;
    bool readable = g_doc.load(app::confPath());
    g_rules = readable ? g_doc.rules() : std::vector<DocRule>{};

    JsonWriter w;
    w.beginObject().str(L"type", L"state").str(L"version", app::kVersion);
    w.flag(L"paused", app::paused()).flag(L"elevated", app::elevated()).flag(L"autostart", app::autostart());
    app::DriverState driver = app::driverState();
    w.str(L"driver", driver == app::DriverOn ? L"on" : driver == app::DriverMissing ? L"missing" : L"unavailable");
    w.num(L"profile", app::profile());
    list(w, L"profiles", cfg.profiles);
    if (loaded && readable) list(w, L"errors", cfg.errors);
    else list(w, L"errors", {L"Could not read keyforge.conf."});

    w.beginObject(L"settings");
    w.num(L"tap_ms", cfg.tapMs).num(L"double_ms", cfg.doubleMs).num(L"chord_ms", cfg.chordMs);
    w.num(L"press_ms", cfg.pressMs).num(L"turbo_hz", cfg.turboHz);
    w.flag(L"notifications", cfg.notifications).flag(L"use_driver", cfg.useDriver);
    w.flag(L"process_injected", cfg.processInjected);
    w.str(L"start_profile", cfg.startProfile < (int)cfg.profiles.size() ? cfg.profiles[cfg.startProfile] : L"default");
    w.endObject();

    list(w, L"sections", readable ? g_doc.sections() : std::vector<std::wstring>{L"global"});
    list(w, L"apps", app::runningApps());
    w.beginArray(L"rules");
    for (const DocRule& r : g_rules) {
        w.beginObject().num(L"id", r.line).flag(L"enabled", r.enabled).str(L"section", r.section);
        w.str(L"trigger", r.trigger).str(L"action", r.action).str(L"note", r.note);
        w.str(L"triggerText", describeTrigger(r.trigger)).str(L"actionText", describeAction(r.action));
        w.str(L"whereText", describeSection(r.section)).endObject();
    }
    w.endArray().endObject();

    if (!force && !g_stateOwed && w.text() == g_lastState) return;
    g_stateOwed = false;
    g_lastState = w.text();
    post(w);
}

// The live key view: a `keys` message, sent only when something in it differs from the last one.
// `force` sends it regardless (watching was just switched on).
void sendKeys(bool force) {
    if (!g_view || !g_pageReady) return;
    if (!force && IsIconic(g_wnd)) return;  // nobody can see it; the next tick catches up
    app::Live s = app::live();
    auto cfg = app::config();
    int profile = app::profile();

    JsonWriter w;
    w.beginObject().str(L"type", L"keys");
    w.beginArray(L"held");
    for (uint16_t vk : s.held) w.str(nullptr, keyName(vk));
    w.endArray();
    list(w, L"layers", s.layers);
    w.str(L"profile", cfg && profile >= 0 && profile < (int)cfg->profiles.size() ? cfg->profiles[profile] : L"default");
    w.str(L"app", s.app);
    // 64-bit counters go out as JSON numbers (exact up to 2^53).
    JsonValue n;
    n.type = JsonValue::Number;
    n.number = (double)s.remapped;
    w.value(L"remapped", n);
    n.number = (double)s.seen;
    w.value(L"seen", n);
    w.flag(L"paused", app::paused()).endObject();

    if (!force && w.text() == g_lastKeys) return;
    g_lastKeys = w.text();
    post(w);
}

// watchKeys: starts or stops the timer that feeds sendKeys. Nothing runs while nobody watches.
void watchKeys(bool on) {
    g_watching = on;
    if (on) {
        g_lastKeys.clear();
        SetTimer(g_wnd, kWatchTimer, kWatchMs, nullptr);
        sendKeys(true);
    } else {
        KillTimer(g_wnd, kWatchTimer);
        g_lastKeys.clear();
    }
}

// ---------------------------------------------------------------- page to host

// Finds the rule the page means by `id`. The file is read again first, and the rule must
// still be the one the page was shown: the file may have been edited by hand since.
bool freshRule(int id, DocRule& out) {
    const DocRule* sent = nullptr;
    for (const DocRule& r : g_rules)
        if (r.line == id) sent = &r;
    if (!sent || !g_doc.load(app::confPath())) return false;
    for (const DocRule& r : g_doc.rules()) {
        if (r.line != id) continue;
        if (r.enabled != sent->enabled || r.section != sent->section || r.trigger != sent->trigger ||
            r.action != sent->action || r.note != sent->note)
            return false;
        out = r;
        return true;
    }
    return false;
}

// Writes g_doc back and applies it. False if the file would not save.
bool commit() {
    if (!g_doc.save(app::confPath())) return false;
    g_quiet = true;
    app::reload(false);
    g_quiet = false;
    return true;
}

std::wstring sentence(std::wstring s) {
    if (!s.empty()) s[0] = (wchar_t)towupper(s[0]);
    return s;
}

// Empty if the rule can be written as one line of keyforge.conf, otherwise what is wrong.
std::wstring checkRule(const std::wstring& section, const std::wstring& trigger, const std::wstring& action) {
    if ((section + trigger + action).find_first_of(L"\r\n") != std::wstring::npos)
        return L"A rule has to fit on one line.";
    if (section.find_first_of(L"[]#") != std::wstring::npos) return L"That is not a valid place for a rule.";
    if (findUnquoted(trigger, L'#') != std::wstring::npos || findUnquoted(action, L'#') != std::wstring::npos)
        return L"A rule cannot contain # outside quoted text.";
    return sentence(ConfDoc::validate(section, trigger, action));
}

std::wstring saveRule(const JsonObject& m) {
    std::wstring section = ConfDoc::normalizeSection(m.str(L"section", L"global"));
    std::wstring trigger = textTrim(m.str(L"trigger")), action = textTrim(m.str(L"action"));
    std::wstring error = checkRule(section, trigger, action);
    if (!error.empty()) return error;

    int id = m.num(L"id", -1);
    if (id < 0) {
        if (!g_doc.load(app::confPath())) return L"Could not read keyforge.conf.";
        g_doc.add(section, trigger, action, textTrim(m.str(L"note")));
    } else {
        DocRule old;
        if (!freshRule(id, old)) return kStale;
        g_doc.update(old, section, trigger, action, textTrim(m.str(L"note")));
    }
    return commit() ? L"" : kNoSave;
}

// toggleRule, deleteRule and duplicateRule: one change to the rule the page named.
template <typename Change>
void changeRule(const JsonObject& m, Change change) {
    DocRule rule;
    if (!freshRule(m.num(L"id", -1), rule)) return toast(kStale, true);
    change(rule);
    if (!commit()) toast(kNoSave, true);
}

void setSetting(const JsonObject& m) {
    std::wstring key = m.str(L"key"), value = m.str(L"value");
    std::wstring error = ConfDoc::checkSetting(key, value);
    if (!error.empty()) return toast(sentence(error) + L".", true);
    if (!g_doc.load(app::confPath())) return toast(L"Could not read keyforge.conf.", true);
    g_doc.setSetting(key, value);
    if (!commit()) toast(kNoSave, true);
}

void browseProgram() {
    wchar_t path[MAX_PATH * 2] = L"";
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_wnd;
    ofn.lpstrFilter = L"Programs\0*.exe;*.bat;*.cmd;*.lnk\0All files\0*.*\0";
    ofn.lpstrFile = path;
    ofn.nMaxFile = ARRAYSIZE(path);
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) path[0] = 0;
    JsonWriter w;
    w.beginObject().str(L"type", L"browsed").str(L"path", path).endObject();
    post(w);
}

bool readFile(const std::wstring& path, std::string& bytes);  // defined below

// "Import from Keyboard Mapper": pick its keys.json, convert it, and add the rules to
// keyforge.conf as one clearly marked block the user can delete. Answers with "imported".
void importKeys() {
    wchar_t path[MAX_PATH * 2] = L"";
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_wnd;
    ofn.lpstrTitle = L"Choose the Keyboard Mapper keys.json to import";
    ofn.lpstrFilter = L"Keyboard Mapper settings\0keys.json;*.json\0All files\0*.*\0";
    ofn.lpstrFile = path;
    ofn.nMaxFile = ARRAYSIZE(path);
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    // Start where Audio Chill keeps it, so most people only press Open.
    std::wstring start;
    wchar_t roaming[MAX_PATH] = L"";
    if (GetEnvironmentVariableW(L"APPDATA", roaming, MAX_PATH)) {
        start = std::wstring(roaming) + L"\\com.audiomultiout.app";
        ofn.lpstrInitialDir = start.c_str();
    }

    JsonWriter w;
    w.beginObject().str(L"type", L"imported");
    if (!GetOpenFileNameW(&ofn)) {  // cancelled: the page shows nothing
        w.flag(L"ok", false).str(L"summary", L"").beginArray(L"notes").endArray().str(L"error", L"").endObject();
        return post(w);
    }

    std::wstring error, conf;
    std::vector<std::wstring> notes;
    std::string bytes;
    bool ok = false;
    if (!readFile(path, bytes)) {
        error = L"That file could not be read.";
    } else {
        std::wstring text;
        int n = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), (int)bytes.size(), nullptr, 0);
        text.resize(n > 0 ? n : 0);
        if (n > 0) MultiByteToWideChar(CP_UTF8, 0, bytes.data(), (int)bytes.size(), text.data(), n);
        if (!text.empty() && text[0] == 0xFEFF) text.erase(0, 1);  // a byte-order mark
        ok = kf::importKeysJson(text, conf, notes);
        if (!ok) error = L"That does not look like a Keyboard Mapper keys.json.";
    }
    if (ok) {
        // Added after what the user already has; nothing of theirs is rewritten.
        if (!g_doc.load(app::confPath())) {
            error = kNoSave, ok = false;
        } else {
            std::wstring merged = g_doc.text();
            if (!merged.empty() && merged.back() != L'\n') merged += L"\r\n";
            merged += L"\r\n# ---- imported from Keyboard Mapper ----\r\n" + conf;
            g_doc.parse(merged);
            if (!commit()) error = kNoSave, ok = false;
        }
    }
    w.flag(L"ok", ok).str(L"summary", notes.empty() ? L"" : notes.back());
    w.beginArray(L"notes");
    for (size_t i = 0; i + 1 < notes.size(); ++i) w.str(nullptr, notes[i]);
    w.endArray().str(L"error", error).endObject();
    post(w);
}

void onMessage(const std::wstring& json) {
    JsonObject m;
    if (!m.parse(json)) return;
    std::wstring cmd = m.str(L"cmd");
    bool state = true;  // most commands answer with the new state

    if (cmd == L"ready") {
        g_pageReady = true;
    } else if (cmd == L"toggleRule") {
        changeRule(m, [&](const DocRule& r) { g_doc.setEnabled(r, m.flag(L"enabled", !r.enabled)); });
    } else if (cmd == L"deleteRule") {
        changeRule(m, [](const DocRule& r) { g_doc.remove(r); });
    } else if (cmd == L"duplicateRule") {
        changeRule(m, [](const DocRule& r) { g_doc.duplicate(r); });
    } else if (cmd == L"saveRule" || cmd == L"validate") {
        bool save = cmd == L"saveRule";
        std::wstring error = save ? saveRule(m)
                                  : checkRule(ConfDoc::normalizeSection(m.str(L"section", L"global")),
                                              textTrim(m.str(L"trigger")), textTrim(m.str(L"action")));
        JsonWriter w;
        w.beginObject().str(L"type", save ? L"saveResult" : L"validation");
        if (const JsonValue* req = m.find(L"req")) w.value(L"req", *req);
        if (save) w.flag(L"ok", error.empty());
        w.str(L"error", error).endObject();
        post(w);
        // A rule that went stale is the one failure the list has to catch up with.
        state = save && (error.empty() || error == kStale);
    } else if (cmd == L"setSetting") {
        setSetting(m);
    } else if (cmd == L"togglePause") {
        g_stateOwed = true;  // the engine thread answers, and that sends the state
        state = false;
        app::togglePause();
    } else if (cmd == L"setProfile") {
        auto cfg = app::config();
        int index = m.num(L"index", -1);
        if (cfg && index >= 0 && index < (int)cfg->profiles.size()) {
            g_stateOwed = true;
            state = false;
            app::setProfile(index);
        }
    } else if (cmd == L"setAutostart") {
        app::setAutostart(m.flag(L"on"));
    } else if (cmd == L"record") {
        state = false;
        app::capture(g_wnd);
    } else if (cmd == L"cancelRecord") {
        state = false;
        app::capture(nullptr);
    } else if (cmd == L"watchKeys") {
        state = false;
        watchKeys(m.flag(L"on"));
    } else if (cmd == L"browseProgram") {
        state = false;
        browseProgram();
    } else if (cmd == L"installDriver") {
        app::installDriver(g_wnd);
    } else if (cmd == L"restartAdmin") {
        state = false;
        app::restartAsAdmin();
    } else if (cmd == L"openConfigFile") {
        state = false;
        app::editFile();
    } else if (cmd == L"openFolder") {
        state = false;
        app::openFolder();
    } else if (cmd == L"importKeys") {
        importKeys();  // and the list refreshes below, whatever happened
    } else if (cmd == L"exit") {
        state = false;
        app::quit();
    } else {
        state = false;
    }
    if (state) sendState(true);
}

void onCaptured(uint16_t vk, uint8_t mods) {
    std::wstring held;
    if (mods & kModCtrl) held += L"ctrl+";
    if (mods & kModAlt) held += L"alt+";
    if (mods & kModShift) held += L"shift+";
    if (mods & kModWin) held += L"win+";
    std::wstring key = keyName(vk);
    JsonWriter w;
    w.beginObject().str(L"type", L"captured").str(L"keys", held + key).str(L"key", key);
    w.str(L"mods", held.empty() ? held : held.substr(0, held.size() - 1)).endObject();
    post(w);
}

// ---------------------------------------------------------------- window

bool systemIsDark() {
    DWORD light = 1, size = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
    return light == 0;
}

// What is behind the page until it has painted, so the window never flashes white.
COLORREF backColor() { return g_dark ? RGB(0x15, 0x16, 0x1A) : RGB(0xF4, 0xF5, 0xF7); }

void applyTheme() {
    g_dark = systemIsDark();
    BOOL dark = g_dark;
    // 20 is DWMWA_USE_IMMERSIVE_DARK_MODE; Windows 10 before 20H1 knew it as 19.
    if (FAILED(DwmSetWindowAttribute(g_wnd, 20, &dark, sizeof(dark))))
        DwmSetWindowAttribute(g_wnd, 19, &dark, sizeof(dark));
    ComPtr<ICoreWebView2Controller2> ctl2;
    if (g_ctl && SUCCEEDED(g_ctl.As(&ctl2)))
        ctl2->put_DefaultBackgroundColor({255, GetRValue(backColor()), GetGValue(backColor()), GetBValue(backColor())});
}

void fitView() {
    if (!g_ctl) return;
    RECT rc;
    GetClientRect(g_wnd, &rc);
    g_ctl->put_Bounds(rc);
}

void reveal() {
    KillTimer(g_wnd, kStartTimer);
    g_wantShow = false;
    if (IsIconic(g_wnd)) ShowWindow(g_wnd, SW_RESTORE);
    else if (!IsWindowVisible(g_wnd))
        ShowWindow(g_wnd, g_haveSpot && g_spot.showCmd == SW_SHOWMAXIMIZED ? SW_SHOWMAXIMIZED : SW_SHOW);
    SetForegroundWindow(g_wnd);
    if (g_ctl) g_ctl->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
}

// Lets go of the browser and the window. Callbacks still on their way are ignored.
void destroy() {
    if (!g_wnd) return;
    ++g_generation;
    app::capture(nullptr);
    if (g_ctl) g_ctl->Close();
    g_view.Reset();
    g_ctl.Reset();
    g_env.Reset();
    g_loaded = g_pageReady = g_wantShow = g_stateOwed = g_watching = false;
    g_lastState.clear();
    g_lastKeys.clear();
    g_rules.clear();
    HWND wnd = g_wnd;
    g_wnd = nullptr;
    DestroyWindow(wnd);
}

void openExternal(const wchar_t* uri) {
    if (uri && (!_wcsnicmp(uri, L"https://", 8) || !_wcsnicmp(uri, L"http://", 7)))
        ShellExecuteW(nullptr, L"open", uri, nullptr, nullptr, SW_SHOWNORMAL);
}

bool readFile(const std::wstring& path, std::string& bytes) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    char buf[8192];
    DWORD got = 0;
    while (ReadFile(f, buf, sizeof(buf), &got, nullptr) && got) bytes.append(buf, got);
    CloseHandle(f);
    return true;
}

// Answers the page's own address from the exe (or, with --page, from that file, read afresh
// each time so a reload picks up edits). Nothing else exists at that address.
void servePage(ICoreWebView2WebResourceRequestedEventArgs* args) {
    ComPtr<ICoreWebView2WebResourceRequest> request;
    LPWSTR uri = nullptr;
    if (FAILED(args->get_Request(&request)) || FAILED(request->get_Uri(&uri))) return;
    bool page = !wcscmp(uri, kPageUrl) || !wcscmp(uri, kOrigin);
    CoTaskMemFree(uri);

    ComPtr<ICoreWebView2WebResourceResponse> response;
    if (page) {
        const void* data = kPlaceholder;
        DWORD size = sizeof(kPlaceholder) - 1;
        std::string file;
        if (!app::pagePath().empty() && readFile(app::pagePath(), file)) {
            data = file.data();
            size = (DWORD)file.size();
        } else if (HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(kPageResource), RT_RCDATA)) {
            data = LockResource(LoadResource(nullptr, res));
            size = SizeofResource(nullptr, res);
        }
        ComPtr<IStream> body;
        body.Attach(SHCreateMemStream((const BYTE*)data, size));
        g_env->CreateWebResourceResponse(body.Get(), 200, L"OK",
                                         L"Content-Type: text/html; charset=utf-8\r\nCache-Control: no-store", &response);
    } else {
        g_env->CreateWebResourceResponse(nullptr, 404, L"Not Found", L"", &response);
    }
    args->put_Response(response.Get());
}

// The browser is up: make it a plain tool window and load the page.
void onController(ICoreWebView2Controller* controller) {
    g_ctl = controller;
    if (FAILED(g_ctl->get_CoreWebView2(&g_view)) || !g_view) {
        PostMessageW(g_wnd, UM_FAILED, 0, 0);
        return;
    }
    applyTheme();
    fitView();

    // --devtools leaves in what a developer wants: Inspect, F12, F5.
    BOOL dev = app::devTools();
    ComPtr<ICoreWebView2Settings> settings;
    if (SUCCEEDED(g_view->get_Settings(&settings))) {
        settings->put_AreDefaultContextMenusEnabled(dev);
        settings->put_AreDevToolsEnabled(dev);
        settings->put_IsZoomControlEnabled(FALSE);
        settings->put_IsStatusBarEnabled(FALSE);
        settings->put_IsBuiltInErrorPageEnabled(FALSE);
        settings->put_AreHostObjectsAllowed(FALSE);
        ComPtr<ICoreWebView2Settings3> s3;
        if (SUCCEEDED(settings.As(&s3))) s3->put_AreBrowserAcceleratorKeysEnabled(dev);
        ComPtr<ICoreWebView2Settings4> s4;
        if (SUCCEEDED(settings.As(&s4))) s4->put_IsPasswordAutosaveEnabled(FALSE), s4->put_IsGeneralAutofillEnabled(FALSE);
        ComPtr<ICoreWebView2Settings5> s5;
        if (SUCCEEDED(settings.As(&s5))) s5->put_IsPinchZoomEnabled(FALSE);
        ComPtr<ICoreWebView2Settings6> s6;
        if (SUCCEEDED(settings.As(&s6))) s6->put_IsSwipeNavigationEnabled(FALSE);
    }

    EventRegistrationToken token;
    // Messages are handled from the window's own queue, not in here: some of them open a
    // dialog, and WebView2 must not be re-entered from inside one of its callbacks.
    g_view->add_WebMessageReceived(
        Callback<ICoreWebView2WebMessageReceivedEventHandler>(
            [](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                LPWSTR source = nullptr, text = nullptr;
                bool ours = SUCCEEDED(args->get_Source(&source)) && source && !wcsncmp(source, kOrigin, wcslen(kOrigin));
                CoTaskMemFree(source);
                if (!ours) return S_OK;
                // The page posts JSON text; an object posted directly is accepted as well.
                if (FAILED(args->TryGetWebMessageAsString(&text))) args->get_WebMessageAsJson(&text);
                if (text && g_wnd) PostMessageW(g_wnd, UM_MESSAGE, 0, (LPARAM) new std::wstring(text));
                CoTaskMemFree(text);
                return S_OK;
            }).Get(),
        &token);
    g_view->AddWebResourceRequestedFilter((std::wstring(kOrigin) + L"*").c_str(), COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
    g_view->add_WebResourceRequested(
        Callback<ICoreWebView2WebResourceRequestedEventHandler>(
            [](ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) -> HRESULT {
                servePage(args);
                return S_OK;
            }).Get(),
        &token);
    // The window shows one page. Links to anywhere else open in the default browser.
    g_view->add_NavigationStarting(
        Callback<ICoreWebView2NavigationStartingEventHandler>(
            [](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
                LPWSTR uri = nullptr;
                args->get_Uri(&uri);
                if (!uri || wcsncmp(uri, kOrigin, wcslen(kOrigin)) != 0) {
                    args->put_Cancel(TRUE);
                    openExternal(uri);
                } else {
                    g_pageReady = false;  // a reload: the new page says "ready" again
                    if (g_wnd) KillTimer(g_wnd, kWatchTimer);  // and asks to watch again
                    g_watching = false;
                }
                CoTaskMemFree(uri);
                return S_OK;
            }).Get(),
        &token);
    g_view->add_NewWindowRequested(
        Callback<ICoreWebView2NewWindowRequestedEventHandler>(
            [](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
                LPWSTR uri = nullptr;
                args->get_Uri(&uri);
                args->put_Handled(TRUE);
                openExternal(uri);
                CoTaskMemFree(uri);
                return S_OK;
            }).Get(),
        &token);
    g_view->add_NavigationCompleted(
        Callback<ICoreWebView2NavigationCompletedEventHandler>(
            [](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs*) -> HRESULT {
                g_loaded = true;
                if (g_wantShow) reveal();
                return S_OK;
            }).Get(),
        &token);
    g_view->add_ProcessFailed(
        Callback<ICoreWebView2ProcessFailedEventHandler>(
            [](ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs* args) -> HRESULT {
                COREWEBVIEW2_PROCESS_FAILED_KIND kind = COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED;
                args->get_ProcessFailedKind(&kind);
                if (kind == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED) PostMessageW(g_wnd, UM_FAILED, 0, 0);
                else if (kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED) g_view->Reload();
                return S_OK;
            }).Get(),
        &token);
    // With the keyboard focus inside the page, Alt+F4 arrives here rather than at the window.
    g_ctl->add_AcceleratorKeyPressed(
        Callback<ICoreWebView2AcceleratorKeyPressedEventHandler>(
            [](ICoreWebView2Controller*, ICoreWebView2AcceleratorKeyPressedEventArgs* args) -> HRESULT {
                COREWEBVIEW2_KEY_EVENT_KIND kind;
                UINT key = 0;
                args->get_KeyEventKind(&kind);
                args->get_VirtualKey(&key);
                if (kind == COREWEBVIEW2_KEY_EVENT_KIND_SYSTEM_KEY_DOWN && key == VK_F4) {
                    args->put_Handled(TRUE);
                    PostMessageW(g_wnd, WM_CLOSE, 0, 0);
                }
                return S_OK;
            }).Get(),
        &token);

    g_ctl->put_IsVisible(TRUE);
    g_view->Navigate(kPageUrl);
}

LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_SIZE:
            if (g_ctl) g_ctl->put_IsVisible(wp != SIZE_MINIMIZED);
            fitView();
            return 0;
        case WM_MOVE:
            if (g_ctl) g_ctl->NotifyParentWindowPositionChanged();
            return 0;
        case WM_GETMINMAXINFO:
            ((MINMAXINFO*)lp)->ptMinTrackSize = {S(760), S(480)};
            return 0;
        case WM_SETFOCUS:
            if (g_ctl) g_ctl->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
            return 0;
        case WM_ERASEBKGND: {
            RECT rc;
            GetClientRect(hwnd, &rc);
            SetDCBrushColor((HDC)wp, backColor());
            FillRect((HDC)wp, &rc, (HBRUSH)GetStockObject(DC_BRUSH));
            return 1;
        }
        case WM_SETTINGCHANGE:
            if (hwnd == g_wnd && lp && !wcscmp((const wchar_t*)lp, L"ImmersiveColorSet")) applyTheme();
            break;
        case WM_TIMER:
            if (wp == kWatchTimer) {
                if (hwnd == g_wnd && g_watching) sendKeys(false);
                else KillTimer(hwnd, kWatchTimer);
                return 0;
            }
            // The browser has had long enough. With a page it is shown as it is; with no
            // browser at all the classic window takes over.
            if (wp == kStartTimer && hwnd == g_wnd) {
                KillTimer(hwnd, kStartTimer);
                if (!g_view) PostMessageW(hwnd, UM_FAILED, 0, 0);
                else if (g_wantShow) reveal();
            }
            return 0;
        case UM_MESSAGE: {
            std::unique_ptr<std::wstring> json((std::wstring*)lp);
            if (hwnd == g_wnd) onMessage(*json);
            return 0;
        }
        case UM_FAILED:
            if (hwnd == g_wnd) {
                destroy();
                app::notify(L"The KeyForge window needs the WebView2 runtime, which did not start. "
                            L"Showing the classic window.");
                ui::useClassic();
            }
            return 0;
        case gui::UM_CAPTURED:
            if (hwnd == g_wnd) onCaptured((uint16_t)wp, (uint8_t)lp);
            return 0;
        case WM_CLOSE:
            g_haveSpot = GetWindowPlacement(hwnd, &g_spot) != 0;
            destroy();
            if (!g_toldTray) {
                g_toldTray = true;
                app::notify(L"KeyForge is still running. Click this icon to open it again, or right-click it to exit.");
            }
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// %LOCALAPPDATA%\KeyForge\WebView2: the browser's profile. The exe's own folder may be
// read-only, which is where it would go by default.
std::wstring userDataFolder() {
    std::wstring dir;
    PWSTR local = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &local))) dir = local;
    CoTaskMemFree(local);
    if (dir.empty()) {
        wchar_t temp[MAX_PATH];
        GetTempPathW(ARRAYSIZE(temp), temp);
        dir = temp;
    }
    if (dir.back() == L'\\') dir.pop_back();
    return dir + L"\\KeyForge\\WebView2";
}

// Creates the hidden window and starts the browser. False if there is no WebView2 here.
bool start() {
    static bool once = false;
    if (!once) {
        once = true;
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        WNDCLASSW wc{};
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hIcon = app::icon();
        wc.lpfnWndProc = wndProc;
        wc.lpszClassName = kClass;
        RegisterClassW(&wc);
    }
    LPWSTR version = nullptr;
    if (FAILED(GetAvailableCoreWebView2BrowserVersionString(nullptr, &version)) || !version) return false;
    CoTaskMemFree(version);

    RECT work{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int w = std::min(S(1000), (int)(work.right - work.left)), h = std::min(S(680), (int)(work.bottom - work.top));
    g_wnd = CreateWindowExW(0, kClass, L"KeyForge", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                            work.left + (work.right - work.left - w) / 2, work.top + (work.bottom - work.top - h) / 2,
                            w, h, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!g_wnd) return false;
    if (g_haveSpot) {
        WINDOWPLACEMENT spot = g_spot;
        spot.showCmd = SW_HIDE;
        SetWindowPlacement(g_wnd, &spot);
    }
    applyTheme();

    int generation = g_generation;
    HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
        nullptr, userDataFolder().c_str(), nullptr,
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [generation](HRESULT result, ICoreWebView2Environment* env) -> HRESULT {
                if (generation != g_generation) return S_OK;
                if (SUCCEEDED(result) && env) {
                    g_env = env;
                    result = env->CreateCoreWebView2Controller(
                        g_wnd, Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                                   [generation](HRESULT result, ICoreWebView2Controller* controller) -> HRESULT {
                                       if (generation != g_generation) {
                                           if (controller) controller->Close();
                                       } else if (SUCCEEDED(result) && controller) {
                                           onController(controller);
                                       } else {
                                           PostMessageW(g_wnd, UM_FAILED, 0, 0);
                                       }
                                       return S_OK;
                                   }).Get());
                }
                if (FAILED(result) || !env) PostMessageW(g_wnd, UM_FAILED, 0, 0);
                return S_OK;
            }).Get());
    if (FAILED(hr)) {
        destroy();
        return false;
    }
    SetTimer(g_wnd, kStartTimer, 10000, nullptr);
    return true;
}

}  // namespace

namespace webui {

bool show() {
    if (!g_wnd && !start()) return false;
    if (g_loaded) reveal();
    else g_wantShow = true;  // appears once the page is in, so it never shows up blank
    return true;
}

void refresh() {
    if (g_wnd && !g_quiet) sendState(false);
}

void close() { destroy(); }

}  // namespace webui
