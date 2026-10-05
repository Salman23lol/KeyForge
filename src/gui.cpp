// The KeyForge window: the list of rules with on/off checkboxes, and the dialog that adds or
// edits one rule. Everything it does ends up as a one-line change to keyforge.conf, so the
// window and hand-editing the file can be mixed freely.
#include <windows.h>

#include <commctrl.h>
#include <commdlg.h>
#include <uxtheme.h>

#include <string>
#include <vector>

#include "app.h"
#include "confdoc.h"
#include "keys.h"

using namespace kf;

namespace {

enum {
    IDC_PAUSE = 200, IDC_PROFILE_LABEL, IDC_PROFILE, IDC_ADMIN, IDC_LIST, IDC_ADD, IDC_EDIT, IDC_DELETE,
    IDC_FILE, IDC_STATUS, IDC_DRIVER,
    IDE_TRIGKIND = 300, IDE_TRIGKEYS, IDE_TRIGREC, IDE_ACTKIND, IDE_VALLABEL, IDE_VALUE, IDE_VALBTN,
    IDE_NUMLABEL, IDE_NUM, IDE_SECTION, IDE_SLOW, IDE_NOTE, IDE_ERROR,
};

const wchar_t kMainClass[] = L"KeyForgeWindow";
const wchar_t kEditClass[] = L"KeyForgeEdit";

const wchar_t* const kTrigKinds[] = {
    L"press this key", L"tap this key quickly", L"hold this key down", L"double-tap this key",
    L"press these keys together",
};
const wchar_t* const kActKinds[] = {
    L"Send a key or shortcut",
    L"Press a key several times",
    L"Type text",
    L"Repeat a key while I hold (turbo)",
    L"Hold a key down until I press again",
    L"Auto-repeat a key, switched on and off",
    L"Do nothing (disable the key)",
    L"Open a program, file or website",
    L"Switch on a layer while I hold",
    L"Switch profile",
    L"Pause or resume KeyForge",
    L"Custom action (advanced)",
};
const wchar_t* const kCommonKeys[] = {
    L"click", L"rclick", L"mclick", L"up", L"down", L"left", L"right", L"enter", L"esc", L"space",
    L"tab", L"backspace", L"delete", L"home", L"end", L"pgup", L"pgdn", L"ctrl+c", L"ctrl+v",
    L"volumeup", L"volumedown", L"mute", L"playpause", L"nexttrack", L"prevtrack",
};

HWND g_main, g_list;
HFONT g_font;
int g_dpi = 96;
ConfDoc g_doc;
std::vector<DocRule> g_rules;
bool g_filling = false;
bool g_toldTray = false;

int S(int v) { return MulDiv(v, g_dpi, 96); }

HWND make(HWND parent, const wchar_t* cls, const wchar_t* text, DWORD style, int id, DWORD ex = 0) {
    HWND h = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, parent,
                             (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(h, WM_SETFONT, (WPARAM)g_font, TRUE);
    return h;
}

void place(HWND parent, int id, int x, int y, int w, int h) { MoveWindow(GetDlgItem(parent, id), x, y, w, h, TRUE); }

std::wstring textOf(HWND h) {
    int n = GetWindowTextLengthW(h);
    std::wstring s(n, L'\0');
    if (n) GetWindowTextW(h, s.data(), n + 1);
    return s;
}
std::wstring textOf(HWND parent, int id) { return textOf(GetDlgItem(parent, id)); }

int selectedRule() {
    int i = ListView_GetNextItem(g_list, -1, LVNI_SELECTED);
    return i >= 0 && i < (int)g_rules.size() ? i : -1;
}

bool saveAndReload() {
    if (!g_doc.save(app::confPath())) {
        MessageBoxW(g_main, L"Could not save keyforge.conf. Is the file read-only or open in another program?",
                    L"KeyForge", MB_OK | MB_ICONWARNING);
        return false;
    }
    app::reload(false);  // also refreshes this window
    return true;
}

// ---------------------------------------------------------------- rule editor

struct EditState {
    HWND dlg = nullptr;
    const DocRule* existing = nullptr;
    int recording = 0;  // 0 = no, 1 = trigger key, 2 = action key
    bool open = true;
    bool saved = false;
};
EditState* g_ed = nullptr;

int comboIndex(HWND dlg, int id) { return (int)SendDlgItemMessageW(dlg, id, CB_GETCURSEL, 0, 0); }

bool valueIsKey(int kind) {
    return kind == AkKey || kind == AkRepeat || kind == AkTurbo || kind == AkToggle || kind == AkToggleTurbo;
}

void stopRecording() {
    if (!g_ed || !g_ed->recording) return;
    app::capture(nullptr);
    g_ed->recording = 0;
    SetDlgItemTextW(g_ed->dlg, IDE_TRIGREC, L"Record");
    if (valueIsKey(comboIndex(g_ed->dlg, IDE_ACTKIND))) SetDlgItemTextW(g_ed->dlg, IDE_VALBTN, L"Record");
}

void startRecording(int which) {
    bool same = g_ed->recording == which;
    stopRecording();
    if (same) return;  // a second click cancels
    g_ed->recording = which;
    SetDlgItemTextW(g_ed->dlg, which == 1 ? IDE_TRIGREC : IDE_VALBTN, L"Press a key...");
    SetFocus(g_ed->dlg);
    app::capture(g_ed->dlg);
}

void onCaptured(uint16_t vk, uint8_t mods) {
    if (!g_ed || !g_ed->recording) return;
    std::wstring keys;
    if (mods & kModCtrl) keys += L"ctrl+";
    if (mods & kModAlt) keys += L"alt+";
    if (mods & kModShift) keys += L"shift+";
    if (mods & kModWin) keys += L"win+";
    keys += keyName(vk);

    HWND dlg = g_ed->dlg;
    if (g_ed->recording == 1) {
        // A chord is recorded one key at a time.
        std::wstring have = textOf(dlg, IDE_TRIGKEYS);
        if (comboIndex(dlg, IDE_TRIGKIND) == TkChord && !have.empty()) keys = have + L"&" + keyName(vk);
        else if (comboIndex(dlg, IDE_TRIGKIND) == TkChord) keys = keyName(vk);
        SetDlgItemTextW(dlg, IDE_TRIGKEYS, keys.c_str());
    } else {
        SetDlgItemTextW(dlg, IDE_VALUE, keys.c_str());
    }
    g_ed->recording = 0;  // the hook has already stopped capturing
    SetDlgItemTextW(dlg, IDE_TRIGREC, L"Record");
    if (valueIsKey(comboIndex(dlg, IDE_ACTKIND))) SetDlgItemTextW(dlg, IDE_VALBTN, L"Record");
}

// Shows only the fields the chosen kind of action needs.
void updateActionFields(HWND dlg) {
    int kind = comboIndex(dlg, IDE_ACTKIND);
    const wchar_t* label = L"";
    const wchar_t* button = nullptr;
    const wchar_t* number = nullptr;
    switch (kind) {
        case AkKey: label = L"Key or shortcut", button = L"Record"; break;
        case AkRepeat: label = L"Key", button = L"Record", number = L"How many times"; break;
        case AkText: label = L"Text"; break;
        case AkTurbo: case AkToggleTurbo: label = L"Key", button = L"Record", number = L"Presses per second"; break;
        case AkToggle: label = L"Key", button = L"Record"; break;
        case AkRun: label = L"Program or link", button = L"Browse..."; break;
        case AkLayer: label = L"Layer name"; break;
        case AkProfile: label = L"Profile name"; break;
        case AkCustom: label = L"Action"; break;
    }
    bool hasValue = kind != AkDisable && kind != AkPause;
    SetDlgItemTextW(dlg, IDE_VALLABEL, label);
    ShowWindow(GetDlgItem(dlg, IDE_VALLABEL), hasValue ? SW_SHOW : SW_HIDE);
    ShowWindow(GetDlgItem(dlg, IDE_VALUE), hasValue ? SW_SHOW : SW_HIDE);
    ShowWindow(GetDlgItem(dlg, IDE_VALBTN), button ? SW_SHOW : SW_HIDE);
    if (button) SetDlgItemTextW(dlg, IDE_VALBTN, button);
    ShowWindow(GetDlgItem(dlg, IDE_NUMLABEL), number ? SW_SHOW : SW_HIDE);
    ShowWindow(GetDlgItem(dlg, IDE_NUM), number ? SW_SHOW : SW_HIDE);
    if (number) {
        SetDlgItemTextW(dlg, IDE_NUMLABEL, number);
        if (GetDlgItemInt(dlg, IDE_NUM, nullptr, FALSE) == 0) SetDlgItemInt(dlg, IDE_NUM, kind == AkRepeat ? 2 : 20, FALSE);
    }
}

void browseForProgram(HWND dlg) {
    wchar_t path[MAX_PATH * 2] = L"";
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = dlg;
    ofn.lpstrFilter = L"Programs\0*.exe;*.bat;*.cmd;*.lnk\0All files\0*.*\0";
    ofn.lpstrFile = path;
    ofn.nMaxFile = ARRAYSIZE(path);
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) SetDlgItemTextW(dlg, IDE_VALUE, path);
}

BOOL CALLBACK addRunningApp(HWND w, LPARAM lp) {
    if (!IsWindowVisible(w) || GetWindow(w, GW_OWNER) || GetWindowTextLengthW(w) == 0) return TRUE;
    if (GetWindowLongW(w, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return TRUE;
    std::wstring exe = app::exeNameOf(w);
    if (exe.empty() || exe == L"keyforge.exe") return TRUE;
    HWND combo = (HWND)lp;
    std::wstring item = L"app:" + exe;
    if (SendMessageW(combo, CB_FINDSTRINGEXACT, (WPARAM)-1, (LPARAM)item.c_str()) == CB_ERR)
        SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)item.c_str());
    return TRUE;
}

// Takes the "press:N" part out of a section name; returns whether there was one.
bool stripPress(std::wstring& section) {
    std::wstring out;
    bool found = false;
    size_t start = 0;
    while (start < section.size()) {
        size_t end = section.find(L' ', start);
        if (end == std::wstring::npos) end = section.size();
        std::wstring tok = section.substr(start, end - start);
        if (tok.rfind(L"press:", 0) == 0) found = true;
        else if (!tok.empty()) out += (out.empty() ? L"" : L" ") + tok;
        start = end + 1;
    }
    section = out;
    return found;
}

bool acceptRule(HWND dlg) {
    TriggerForm tf{comboIndex(dlg, IDE_TRIGKIND), textOf(dlg, IDE_TRIGKEYS)};
    ActionForm af{comboIndex(dlg, IDE_ACTKIND), textOf(dlg, IDE_VALUE), (int)GetDlgItemInt(dlg, IDE_NUM, nullptr, FALSE)};
    std::wstring section = ConfDoc::normalizeSection(textOf(dlg, IDE_SECTION));
    if (section == L"everywhere") section = L"global";
    stripPress(section);
    if (IsDlgButtonChecked(dlg, IDE_SLOW)) section += L" press:80";
    section = ConfDoc::normalizeSection(section);

    std::wstring error;
    if (af.kind != AkDisable && af.kind != AkPause && textTrim(af.value).empty())
        error = L"Fill in what KeyForge should send.";
    std::wstring trigger = buildTrigger(tf), action = buildAction(af);
    if (error.empty()) error = ConfDoc::validate(section, trigger, action);
    if (!error.empty()) {
        error[0] = (wchar_t)towupper(error[0]);
        SetDlgItemTextW(dlg, IDE_ERROR, error.c_str());
        return false;
    }

    std::wstring note = textOf(dlg, IDE_NOTE);
    if (g_ed->existing) g_doc.update(*g_ed->existing, section, trigger, action, note);
    else g_doc.add(section, trigger, action, note);
    return true;
}

LRESULT CALLBACK editProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_COMMAND:
            switch (LOWORD(wp)) {
                case IDE_TRIGREC: startRecording(1); return 0;
                case IDE_VALBTN:
                    if (comboIndex(dlg, IDE_ACTKIND) == AkRun) browseForProgram(dlg);
                    else startRecording(2);
                    return 0;
                case IDE_ACTKIND:
                    if (HIWORD(wp) == CBN_SELCHANGE) {
                        stopRecording();
                        updateActionFields(dlg);
                    }
                    return 0;
                case IDOK:
                    stopRecording();
                    if (acceptRule(dlg)) g_ed->saved = true, g_ed->open = false;
                    return 0;
                case IDCANCEL:
                    stopRecording();
                    g_ed->open = false;
                    return 0;
            }
            break;
        case gui::UM_CAPTURED:
            onCaptured((uint16_t)wp, (uint8_t)lp);
            return 0;
        case WM_CTLCOLORSTATIC:
            if (GetDlgCtrlID((HWND)lp) == IDE_ERROR) {
                SetTextColor((HDC)wp, RGB(190, 40, 30));
                SetBkMode((HDC)wp, TRANSPARENT);
                return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
            }
            break;
        case WM_CLOSE:
            stopRecording();
            g_ed->open = false;
            return 0;
    }
    return DefWindowProcW(dlg, msg, wp, lp);
}

// Returns true if a rule was added or changed.
bool editRule(const DocRule* existing) {
    EditState st;
    st.existing = existing;
    g_ed = &st;

    DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU, ex = WS_EX_DLGMODALFRAME;
    RECT rc{0, 0, S(560), S(392)};
    AdjustWindowRectEx(&rc, style, FALSE, ex);
    RECT owner;
    GetWindowRect(g_main, &owner);
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    HWND dlg = st.dlg = CreateWindowExW(ex, kEditClass, existing ? L"Edit rule" : L"Add rule", style,
                                        owner.left + (owner.right - owner.left - w) / 2,
                                        owner.top + (owner.bottom - owner.top - h) / 2, w, h, g_main, nullptr,
                                        GetModuleHandleW(nullptr), nullptr);

    const int m = S(16), labelW = S(128), fx = m + labelW, row = S(36), ctl = S(26), fieldW = S(290), btnW = S(104);
    int y = m;
    auto label = [&](const wchar_t* text, int id = -1) {
        HWND l = make(dlg, L"STATIC", text, 0, id);
        MoveWindow(l, m, y + S(4), labelW - S(8), ctl, TRUE);
    };
    const DWORD list = CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, editable = CBS_DROPDOWN | CBS_AUTOHSCROLL | WS_VSCROLL | WS_TABSTOP;

    label(L"When I");
    make(dlg, L"COMBOBOX", L"", list, IDE_TRIGKIND);
    place(dlg, IDE_TRIGKIND, fx, y, fieldW, S(300));
    y += row;
    label(L"Key");
    make(dlg, L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, IDE_TRIGKEYS, WS_EX_CLIENTEDGE);
    place(dlg, IDE_TRIGKEYS, fx, y, fieldW, ctl);
    make(dlg, L"BUTTON", L"Record", WS_TABSTOP, IDE_TRIGREC);
    place(dlg, IDE_TRIGREC, fx + fieldW + S(8), y - S(1), btnW, ctl + S(2));
    y += row + S(6);
    label(L"KeyForge will");
    make(dlg, L"COMBOBOX", L"", list, IDE_ACTKIND);
    place(dlg, IDE_ACTKIND, fx, y, fieldW + S(8) + btnW, S(400));
    y += row;
    label(L"", IDE_VALLABEL);
    make(dlg, L"COMBOBOX", L"", editable, IDE_VALUE);
    place(dlg, IDE_VALUE, fx, y, fieldW, S(300));
    make(dlg, L"BUTTON", L"Record", WS_TABSTOP, IDE_VALBTN);
    place(dlg, IDE_VALBTN, fx + fieldW + S(8), y - S(1), btnW, ctl + S(2));
    y += row;
    label(L"", IDE_NUMLABEL);
    make(dlg, L"EDIT", L"", WS_TABSTOP | ES_NUMBER, IDE_NUM, WS_EX_CLIENTEDGE);
    place(dlg, IDE_NUM, fx, y, S(70), ctl);
    y += row + S(6);
    label(L"Only in");
    make(dlg, L"COMBOBOX", L"", editable, IDE_SECTION);
    place(dlg, IDE_SECTION, fx, y, fieldW + S(8) + btnW, S(300));
    y += row;
    make(dlg, L"BUTTON", L"Extra slow presses (80 ms), for games that still miss them", BS_AUTOCHECKBOX | WS_TABSTOP, IDE_SLOW);
    place(dlg, IDE_SLOW, fx, y, fieldW + S(8) + btnW, ctl);
    y += row;
    label(L"Note");
    make(dlg, L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, IDE_NOTE, WS_EX_CLIENTEDGE);
    place(dlg, IDE_NOTE, fx, y, fieldW + S(8) + btnW, ctl);
    y += row;
    make(dlg, L"STATIC", L"", 0, IDE_ERROR);
    place(dlg, IDE_ERROR, m, y, S(560) - 2 * m, S(36));
    y += S(40);
    make(dlg, L"BUTTON", existing ? L"Save" : L"Add rule", BS_DEFPUSHBUTTON | WS_TABSTOP, IDOK);
    place(dlg, IDOK, S(560) - m - 2 * btnW - S(8), y, btnW, S(30));
    make(dlg, L"BUTTON", L"Cancel", WS_TABSTOP, IDCANCEL);
    place(dlg, IDCANCEL, S(560) - m - btnW, y, btnW, S(30));

    for (const wchar_t* k : kTrigKinds) SendDlgItemMessageW(dlg, IDE_TRIGKIND, CB_ADDSTRING, 0, (LPARAM)k);
    for (const wchar_t* k : kActKinds) SendDlgItemMessageW(dlg, IDE_ACTKIND, CB_ADDSTRING, 0, (LPARAM)k);
    for (const wchar_t* k : kCommonKeys) SendDlgItemMessageW(dlg, IDE_VALUE, CB_ADDSTRING, 0, (LPARAM)k);
    HWND sections = GetDlgItem(dlg, IDE_SECTION);
    SendMessageW(sections, CB_ADDSTRING, 0, (LPARAM)L"Everywhere");
    for (const std::wstring& s : g_doc.sections())
        if (s != L"global") SendMessageW(sections, CB_ADDSTRING, 0, (LPARAM)s.c_str());
    EnumWindows(addRunningApp, (LPARAM)sections);

    TriggerForm tf;
    ActionForm af;
    std::wstring section = L"global";
    if (existing) {
        tf = classifyTrigger(existing->trigger);
        af = classifyAction(existing->action);
        section = existing->section;
        SetDlgItemTextW(dlg, IDE_NOTE, existing->note.c_str());
    }
    if ((af.kind == AkTurbo || af.kind == AkToggleTurbo) && af.number == 0)
        af.number = app::config() ? app::config()->turboHz : 20;
    CheckDlgButton(dlg, IDE_SLOW, stripPress(section) ? BST_CHECKED : BST_UNCHECKED);
    section = ConfDoc::normalizeSection(section);
    SendDlgItemMessageW(dlg, IDE_TRIGKIND, CB_SETCURSEL, tf.kind, 0);
    SetDlgItemTextW(dlg, IDE_TRIGKEYS, tf.keys.c_str());
    SendDlgItemMessageW(dlg, IDE_ACTKIND, CB_SETCURSEL, af.kind, 0);
    SetDlgItemTextW(dlg, IDE_VALUE, af.value.c_str());
    if (af.number > 0) SetDlgItemInt(dlg, IDE_NUM, af.number, FALSE);
    SetDlgItemTextW(dlg, IDE_SECTION, section == L"global" ? L"Everywhere" : section.c_str());
    updateActionFields(dlg);

    EnableWindow(g_main, FALSE);
    ShowWindow(dlg, SW_SHOW);
    SetFocus(GetDlgItem(dlg, existing ? IDE_VALUE : IDE_TRIGREC));
    MSG msg{};
    while (st.open && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (IsDialogMessageW(dlg, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (st.open && msg.message == WM_QUIT) PostQuitMessage((int)msg.wParam);
    app::capture(nullptr);
    g_ed = nullptr;
    EnableWindow(g_main, TRUE);
    SetForegroundWindow(g_main);
    DestroyWindow(dlg);
    return st.saved;
}

// ---------------------------------------------------------------- main window

void fillList() {
    int keep = selectedRule();
    g_filling = true;
    SendMessageW(g_list, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(g_list);
    for (int i = 0; i < (int)g_rules.size(); ++i) {
        const DocRule& r = g_rules[i];
        std::wstring cells[4] = {describeTrigger(r.trigger), describeAction(r.action), describeSection(r.section), r.note};
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = i;
        item.pszText = cells[0].data();
        ListView_InsertItem(g_list, &item);
        for (int c = 1; c < 4; ++c) ListView_SetItemText(g_list, i, c, cells[c].data());
        ListView_SetCheckState(g_list, i, r.enabled);
    }
    if (keep >= 0 && keep < (int)g_rules.size()) {
        ListView_SetItemState(g_list, keep, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_EnsureVisible(g_list, keep, FALSE);
    }
    SendMessageW(g_list, WM_SETREDRAW, TRUE, 0);
    g_filling = false;
}

void updateButtons() {
    bool sel = selectedRule() >= 0;
    EnableWindow(GetDlgItem(g_main, IDC_EDIT), sel);
    EnableWindow(GetDlgItem(g_main, IDC_DELETE), sel);
}

void updateHeader() {
    SetDlgItemTextW(g_main, IDC_PAUSE, app::paused() ? L"KeyForge is PAUSED  -  click to switch on"
                                                    : L"KeyForge is ON  -  click to pause");
    auto cfg = app::config();
    bool manyProfiles = cfg && cfg->profiles.size() > 1;
    HWND combo = GetDlgItem(g_main, IDC_PROFILE);
    ShowWindow(combo, manyProfiles ? SW_SHOW : SW_HIDE);
    ShowWindow(GetDlgItem(g_main, IDC_PROFILE_LABEL), manyProfiles ? SW_SHOW : SW_HIDE);
    SendMessageW(combo, CB_RESETCONTENT, 0, 0);
    if (manyProfiles) {
        for (const std::wstring& p : cfg->profiles) SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)p.c_str());
        SendMessageW(combo, CB_SETCURSEL, app::profile(), 0);
    }

    int on = 0;
    for (const DocRule& r : g_rules) on += r.enabled;
    std::wstring status;
    if (cfg && !cfg->errors.empty())
        status = std::to_wstring(cfg->errors.size()) + L" problem(s) in the config file - click here for details.";
    else
        status = std::to_wstring(on) + L" of " + std::to_wstring(g_rules.size()) +
                 L" rules on. " +
                 (app::driverState() == app::DriverOn ? L"Driver mode: keys are sent as a real keyboard. "
                                                      : L"Standard mode. ") +
                 L"Closing this window keeps KeyForge running in the tray.";
    SetDlgItemTextW(g_main, IDC_STATUS, status.c_str());
}

void layout() {
    RECT rc;
    GetClientRect(g_main, &rc);
    int w = rc.right, h = rc.bottom, m = S(12);
    place(g_main, IDC_PAUSE, m, m, S(270), S(32));
    place(g_main, IDC_PROFILE_LABEL, m + S(286), m + S(8), S(50), S(22));
    place(g_main, IDC_PROFILE, m + S(336), m + S(4), S(150), S(300));
    place(g_main, IDC_ADMIN, w - m - S(180), m, S(180), S(32));
    place(g_main, IDC_DRIVER, w - m - S(180) - (app::elevated() ? 0 : S(188)), m, S(180), S(32));
    int top = m + S(44), bottom = h - S(84);
    MoveWindow(g_list, m, top, w - 2 * m, bottom - top, TRUE);
    int by = h - S(74);
    place(g_main, IDC_ADD, m, by, S(120), S(32));
    place(g_main, IDC_EDIT, m + S(128), by, S(90), S(32));
    place(g_main, IDC_DELETE, m + S(226), by, S(90), S(32));
    place(g_main, IDC_FILE, w - m - S(150), by, S(150), S(32));
    place(g_main, IDC_STATUS, m, h - S(32), w - 2 * m, S(22));

    int used = 0;
    for (int c = 0; c < 3; ++c) used += ListView_GetColumnWidth(g_list, c);
    int rest = w - 2 * m - used - GetSystemMetrics(SM_CXVSCROLL) - S(6);
    ListView_SetColumnWidth(g_list, 3, rest > S(120) ? rest : S(120));
}

void addRule() {
    if (editRule(nullptr)) saveAndReload();
}

void editSelected() {
    int i = selectedRule();
    if (i < 0) return;
    DocRule copy = g_rules[i];
    if (editRule(&copy)) saveAndReload();
}

void deleteSelected() {
    int i = selectedRule();
    if (i < 0) return;
    std::wstring q = L"Delete this rule?\n\n" + describeTrigger(g_rules[i].trigger) + L"  ->  " + describeAction(g_rules[i].action);
    if (MessageBoxW(g_main, q.c_str(), L"KeyForge", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    g_doc.remove(g_rules[i]);
    saveAndReload();
}

LRESULT CALLBACK mainProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            g_main = hwnd;
            make(hwnd, L"BUTTON", L"", WS_TABSTOP, IDC_PAUSE);
            make(hwnd, L"STATIC", L"Profile", 0, IDC_PROFILE_LABEL);
            make(hwnd, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, IDC_PROFILE);
            HWND admin = make(hwnd, L"BUTTON", L"Restart as administrator", WS_TABSTOP, IDC_ADMIN);
            if (app::elevated()) ShowWindow(admin, SW_HIDE);
            HWND driver = make(hwnd, L"BUTTON", L"Install game driver...", WS_TABSTOP, IDC_DRIVER);
            if (app::driverState() != app::DriverMissing) ShowWindow(driver, SW_HIDE);
            g_list = make(hwnd, WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_TABSTOP, IDC_LIST,
                          WS_EX_CLIENTEDGE);
            ListView_SetExtendedListViewStyle(g_list, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
            SetWindowTheme(g_list, L"Explorer", nullptr);
            const wchar_t* titles[4] = {L"When I", L"KeyForge will", L"Only in", L"Note"};
            const int widths[4] = {210, 290, 150, 200};
            for (int c = 0; c < 4; ++c) {
                LVCOLUMNW col{};
                col.mask = LVCF_TEXT | LVCF_WIDTH;
                col.pszText = (LPWSTR)titles[c];
                col.cx = S(widths[c]);
                ListView_InsertColumn(g_list, c, &col);
            }
            make(hwnd, L"BUTTON", L"Add rule...", WS_TABSTOP, IDC_ADD);
            make(hwnd, L"BUTTON", L"Edit...", WS_TABSTOP, IDC_EDIT);
            make(hwnd, L"BUTTON", L"Delete", WS_TABSTOP, IDC_DELETE);
            make(hwnd, L"BUTTON", L"Open config file", WS_TABSTOP, IDC_FILE);
            make(hwnd, L"STATIC", L"", SS_NOTIFY | SS_ENDELLIPSIS, IDC_STATUS);
            return 0;
        }
        case WM_SIZE:
            layout();
            return 0;
        case WM_GETMINMAXINFO: {
            MINMAXINFO* mm = (MINMAXINFO*)lp;
            mm->ptMinTrackSize = {S(700), S(380)};
            return 0;
        }
        case WM_COMMAND:
            switch (LOWORD(wp)) {
                case IDC_PAUSE: app::togglePause(); break;
                case IDC_PROFILE:
                    if (HIWORD(wp) == CBN_SELCHANGE) app::setProfile((int)SendMessageW((HWND)lp, CB_GETCURSEL, 0, 0));
                    break;
                case IDC_ADMIN: app::restartAsAdmin(); break;
                case IDC_DRIVER: app::installDriver(hwnd); break;
                case IDC_ADD: addRule(); break;
                case IDC_EDIT: editSelected(); break;
                case IDC_DELETE: deleteSelected(); break;
                case IDC_FILE: app::editFile(); break;
                case IDC_STATUS:
                    if (app::config() && !app::config()->errors.empty()) app::showProblems(hwnd);
                    break;
            }
            return 0;
        case WM_NOTIFY: {
            const NMHDR* hdr = (const NMHDR*)lp;
            if (hdr->idFrom != IDC_LIST) break;
            if (hdr->code == LVN_ITEMCHANGED && !g_filling) {
                const NMLISTVIEW* lv = (const NMLISTVIEW*)lp;
                if ((lv->uChanged & LVIF_STATE) && ((lv->uNewState ^ lv->uOldState) & LVIS_STATEIMAGEMASK) &&
                    lv->iItem >= 0 && lv->iItem < (int)g_rules.size()) {
                    bool on = (lv->uNewState & LVIS_STATEIMAGEMASK) == INDEXTOSTATEIMAGEMASK(2);
                    if (on != g_rules[lv->iItem].enabled) {
                        g_doc.setEnabled(g_rules[lv->iItem], on);
                        saveAndReload();
                    }
                }
                updateButtons();
            } else if (hdr->code == NM_DBLCLK) {
                editSelected();
            } else if (hdr->code == LVN_KEYDOWN && ((const NMLVKEYDOWN*)lp)->wVKey == VK_DELETE) {
                deleteSelected();
            }
            return 0;
        }
        case WM_CTLCOLORSTATIC:
            SetBkMode((HDC)wp, TRANSPARENT);
            if (GetDlgCtrlID((HWND)lp) == IDC_STATUS && app::config() && !app::config()->errors.empty())
                SetTextColor((HDC)wp, RGB(190, 40, 30));
            return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
        case WM_CLOSE:
            ShowWindow(hwnd, SW_HIDE);
            if (!g_toldTray) {
                g_toldTray = true;
                app::notify(L"KeyForge is still running. Click this icon to open it again, or right-click it to exit.");
            }
            return 0;
        case WM_DESTROY:
            g_main = g_list = nullptr;
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void createMainWindow() {
    HINSTANCE inst = GetModuleHandleW(nullptr);
    g_dpi = (int)GetDpiForSystem();
    NONCLIENTMETRICSW ncm{sizeof(ncm)};
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0);
    g_font = CreateFontIndirectW(&ncm.lfMessageFont);

    WNDCLASSW wc{};
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.hIcon = app::icon();
    wc.lpfnWndProc = mainProc;
    wc.lpszClassName = kMainClass;
    RegisterClassW(&wc);
    wc.lpfnWndProc = editProc;
    wc.lpszClassName = kEditClass;
    RegisterClassW(&wc);

    int w = S(960), h = S(580);
    CreateWindowExW(0, kMainClass, L"KeyForge", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                    (GetSystemMetrics(SM_CXSCREEN) - w) / 2, (GetSystemMetrics(SM_CYSCREEN) - h) / 2, w, h, nullptr,
                    nullptr, inst, nullptr);
}

}  // namespace

namespace gui {

void refresh() {
    if (!g_main) return;
    if (g_doc.load(app::confPath())) g_rules = g_doc.rules();
    fillList();
    updateHeader();
    updateButtons();
    InvalidateRect(GetDlgItem(g_main, IDC_STATUS), nullptr, TRUE);
}

void show() {
    if (!g_main) {
        createMainWindow();
        refresh();
    }
    if (IsIconic(g_main)) ShowWindow(g_main, SW_RESTORE);
    ShowWindow(g_main, SW_SHOW);
    SetForegroundWindow(g_main);
}

bool translate(MSG* msg) { return g_main && IsWindowVisible(g_main) && IsDialogMessageW(g_main, msg); }

}  // namespace gui
