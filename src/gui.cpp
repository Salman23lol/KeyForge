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
    IDC_FILE, IDC_STATUS, IDC_DRIVER, IDC_TITLE, IDC_SUBTITLE, IDC_SEARCH,
    IDE_TRIGKIND = 300, IDE_TRIGKEYS, IDE_TRIGREC, IDE_ACTKIND, IDE_VALLABEL, IDE_VALUE, IDE_VALBTN,
    IDE_NUMLABEL, IDE_NUM, IDE_SECTION, IDE_PRESSLABEL, IDE_PRESS, IDE_PRESSHELP, IDE_NOTE, IDE_ERROR,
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

HWND g_main, g_list, g_search;
HFONT g_font, g_titleFont;
int g_dpi = 96;
ConfDoc g_doc;
std::vector<DocRule> g_rules;
std::vector<int> g_visibleRules;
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
    int row = ListView_GetNextItem(g_list, -1, LVNI_SELECTED);
    return row >= 0 && row < (int)g_visibleRules.size() ? g_visibleRules[row] : -1;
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

bool canSetPressTiming(HWND dlg) {
    int kind = comboIndex(dlg, IDE_ACTKIND);
    return kind == AkCustom ||
           (kind == AkRepeat && GetDlgItemInt(dlg, IDE_NUM, nullptr, FALSE) > 1);
}

void updatePressTimingField(HWND dlg) {
    BOOL valid = FALSE;
    int repeats = GetDlgItemInt(dlg, IDE_NUM, &valid, FALSE);
    bool enabled = comboIndex(dlg, IDE_ACTKIND) == AkCustom || (valid && repeats > 1);
    EnableWindow(GetDlgItem(dlg, IDE_PRESS), enabled);
    SetDlgItemTextW(dlg, IDE_PRESSHELP,
                    enabled ? L"Blank uses the section timing; 0 is instant; 1-1000 controls press and gap."
                            : L"Available for repeated keys and custom sequences.");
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
    updatePressTimingField(dlg);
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

bool acceptRule(HWND dlg) {
    TriggerForm tf{comboIndex(dlg, IDE_TRIGKIND), textOf(dlg, IDE_TRIGKEYS)};
    ActionForm af{comboIndex(dlg, IDE_ACTKIND), textOf(dlg, IDE_VALUE), (int)GetDlgItemInt(dlg, IDE_NUM, nullptr, FALSE)};
    std::wstring section = ConfDoc::normalizeSection(textOf(dlg, IDE_SECTION));
    if (section == L"everywhere") section = L"global";
    std::wstring press = textOf(dlg, IDE_PRESS);
    if (canSetPressTiming(dlg) && !press.empty()) {
        BOOL valid = FALSE;
        UINT value = GetDlgItemInt(dlg, IDE_PRESS, &valid, FALSE);
        if (!valid || value > 1000) {
            SetDlgItemTextW(dlg, IDE_ERROR, L"Press timing must be a whole number from 0 to 1000 ms.");
            return false;
        }
        af.pressMs = (int)value;
    }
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
                case IDE_NUM:
                    if (HIWORD(wp) == EN_CHANGE) updatePressTimingField(dlg);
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
    RECT rc{0, 0, S(640), S(500)};
    AdjustWindowRectEx(&rc, style, FALSE, ex);
    RECT owner;
    GetWindowRect(g_main, &owner);
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    HWND dlg = st.dlg = CreateWindowExW(ex, kEditClass, existing ? L"Edit rule" : L"Add rule", style,
                                        owner.left + (owner.right - owner.left - w) / 2,
                                        owner.top + (owner.bottom - owner.top - h) / 2, w, h, g_main, nullptr,
                                        GetModuleHandleW(nullptr), nullptr);

    const int m = S(20), labelW = S(142), fx = m + labelW, row = S(36), ctl = S(26), fieldW = S(340), btnW = S(104);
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
    label(L"Press timing (ms)");
    make(dlg, L"EDIT", L"", WS_TABSTOP | ES_NUMBER, IDE_PRESS, WS_EX_CLIENTEDGE);
    place(dlg, IDE_PRESS, fx, y, S(86), ctl);
    make(dlg, L"STATIC", L"", 0, IDE_PRESSHELP);
    place(dlg, IDE_PRESSHELP, fx + S(98), y + S(4), fieldW + S(8) + btnW - S(98), ctl);
    y += row;
    label(L"Note");
    make(dlg, L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, IDE_NOTE, WS_EX_CLIENTEDGE);
    place(dlg, IDE_NOTE, fx, y, fieldW + S(8) + btnW, ctl);
    y += row;
    make(dlg, L"STATIC", L"", 0, IDE_ERROR);
    place(dlg, IDE_ERROR, m, y, S(640) - 2 * m, S(36));
    y += S(40);
    make(dlg, L"BUTTON", existing ? L"Save" : L"Add rule", BS_DEFPUSHBUTTON | WS_TABSTOP, IDOK);
    place(dlg, IDOK, S(640) - m - 2 * btnW - S(8), y, btnW, S(30));
    make(dlg, L"BUTTON", L"Cancel", WS_TABSTOP, IDCANCEL);
    place(dlg, IDCANCEL, S(640) - m - btnW, y, btnW, S(30));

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
    section = ConfDoc::normalizeSection(section);
    SendDlgItemMessageW(dlg, IDE_TRIGKIND, CB_SETCURSEL, tf.kind, 0);
    SetDlgItemTextW(dlg, IDE_TRIGKEYS, tf.keys.c_str());
    SendDlgItemMessageW(dlg, IDE_ACTKIND, CB_SETCURSEL, af.kind, 0);
    SetDlgItemTextW(dlg, IDE_VALUE, af.value.c_str());
    if (af.number > 0) SetDlgItemInt(dlg, IDE_NUM, af.number, FALSE);
    if (af.pressMs >= 0) SetDlgItemInt(dlg, IDE_PRESS, af.pressMs, FALSE);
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
    std::wstring filter = textLower(textTrim(textOf(g_main, IDC_SEARCH)));
    g_filling = true;
    SendMessageW(g_list, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(g_list);
    g_visibleRules.clear();
    for (int i = 0; i < (int)g_rules.size(); ++i) {
        const DocRule& r = g_rules[i];
        std::wstring cells[4] = {describeTrigger(r.trigger), describeAction(r.action), describeSection(r.section), r.note};
        std::wstring searchable = textLower(cells[0] + L" " + cells[1] + L" " + cells[2] + L" " + cells[3]);
        if (!filter.empty() && searchable.find(filter) == std::wstring::npos) continue;
        int row = (int)g_visibleRules.size();
        g_visibleRules.push_back(i);
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = row;
        item.pszText = cells[0].data();
        ListView_InsertItem(g_list, &item);
        for (int c = 1; c < 4; ++c) ListView_SetItemText(g_list, row, c, cells[c].data());
        ListView_SetCheckState(g_list, row, r.enabled);
    }
    for (int row = 0; keep >= 0 && row < (int)g_visibleRules.size(); ++row) {
        if (g_visibleRules[row] != keep) continue;
        ListView_SetItemState(g_list, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_EnsureVisible(g_list, row, FALSE);
        break;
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
    SetDlgItemTextW(g_main, IDC_PAUSE, app::paused() ? L"Resume KeyForge" : L"Pause KeyForge");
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
        status = L"Showing " + std::to_wstring(g_visibleRules.size()) + L" of " +
                 std::to_wstring(g_rules.size()) + L" rules; " + std::to_wstring(on) +
                 L" enabled overall. " +
                 (app::driverState() == app::DriverOn ? L"Driver mode: keys are sent as a real keyboard. "
                                                      : L"Standard mode. ") +
                 L"Closing this window keeps KeyForge running in the tray.";
    SetDlgItemTextW(g_main, IDC_STATUS, status.c_str());
}

void layout() {
    RECT rc;
    GetClientRect(g_main, &rc);
    int w = rc.right, h = rc.bottom, m = S(12);
    place(g_main, IDC_TITLE, m, m, S(260), S(30));
    place(g_main, IDC_SUBTITLE, m, m + S(30), S(370), S(22));
    place(g_main, IDC_PAUSE, m, m + S(58), S(270), S(34));
    place(g_main, IDC_PROFILE_LABEL, m + S(286), m + S(66), S(50), S(22));
    place(g_main, IDC_PROFILE, m + S(336), m + S(62), S(150), S(300));
    place(g_main, IDC_ADMIN, w - m - S(180), m + S(58), S(180), S(34));
    place(g_main, IDC_DRIVER, w - m - S(180) - (app::elevated() ? 0 : S(188)), m + S(58), S(180), S(34));
    place(g_main, IDC_SEARCH, m, m + S(104), w - 2 * m, S(30));
    int top = m + S(144), bottom = h - S(84);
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
            make(hwnd, L"STATIC", L"KeyForge", 0, IDC_TITLE);
            SendMessageW(GetDlgItem(hwnd, IDC_TITLE), WM_SETFONT, (WPARAM)g_titleFont, TRUE);
            make(hwnd, L"STATIC", L"Small changes to your keyboard, right when you need them.", 0, IDC_SUBTITLE);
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
            g_search = make(hwnd, L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, IDC_SEARCH, WS_EX_CLIENTEDGE);
            SendMessageW(g_search, EM_SETCUEBANNER, TRUE, (LPARAM)L"Find a trigger, action, app, or note");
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
            mm->ptMinTrackSize = {S(900), S(460)};
            return 0;
        }
        case WM_COMMAND:
            switch (LOWORD(wp)) {
                case IDC_PAUSE: app::togglePause(); break;
                case IDC_SEARCH:
                    if (HIWORD(wp) == EN_CHANGE) {
                        fillList();
                        updateHeader();
                        updateButtons();
                    }
                    break;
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
                    lv->iItem >= 0 && lv->iItem < (int)g_visibleRules.size()) {
                    int rule = g_visibleRules[lv->iItem];
                    bool on = (lv->uNewState & LVIS_STATEIMAGEMASK) == INDEXTOSTATEIMAGEMASK(2);
                    if (on != g_rules[rule].enabled) {
                        g_doc.setEnabled(g_rules[rule], on);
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
            if (GetDlgCtrlID((HWND)lp) == IDC_TITLE)
                SetTextColor((HDC)wp, GetSysColor(COLOR_HIGHLIGHT));
            else if (GetDlgCtrlID((HWND)lp) == IDC_STATUS && app::config() && !app::config()->errors.empty())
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
            g_main = g_list = g_search = nullptr;
            if (g_titleFont) DeleteObject(g_titleFont), g_titleFont = nullptr;
            if (g_font) DeleteObject(g_font), g_font = nullptr;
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
    LOGFONTW title = ncm.lfMessageFont;
    title.lfHeight = MulDiv(title.lfHeight, 5, 4);
    title.lfWeight = FW_BOLD;
    g_titleFont = CreateFontIndirectW(&title);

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

    int w = S(1040), h = S(660);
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
