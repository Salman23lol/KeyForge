#pragma once
#include <windows.h>

#include <memory>
#include <string>
#include <vector>

#include "config.h"

// What the windows (webui.cpp, gui.cpp) need from the shell (main.cpp). UI thread only.
namespace app {

constexpr wchar_t kVersion[] = L"1.2";


const std::wstring& confPath();
std::shared_ptr<const kf::Config> config();
bool paused();
int profile();
HICON icon();

// A snapshot of what the keyboard hook has seen, for the window's live key view. Cheap to take;
// UI thread only (the layer names are copied under a lock the hook never touches).
struct Live {
    std::vector<uint16_t> held;         // physically held keys (virtual-key codes), modifiers first
    std::vector<std::wstring> layers;   // names of the active layers
    std::wstring app;                   // foreground program, lower-case exe name, may be empty
    uint64_t seen = 0;                  // key events the hook has handed to the engine
    uint64_t remapped = 0;              // ...of which were swallowed or replaced
};
Live live();

bool reload(bool announce);  // re-read keyforge.conf; false if it could not be read
void togglePause();
void setProfile(int index);
bool elevated();
void restartAsAdmin();

enum DriverState {
    DriverOn,           // keys are going through the Interception driver
    DriverMissing,      // the installer is next to the exe but the driver is not installed
    DriverUnavailable,  // no installer shipped: standard mode only
};
DriverState driverState();
void installDriver(HWND owner);  // installs, or removes if it is already on; asks first
void editFile();
void openFolder();               // the folder holding keyforge.conf
bool autostart();                // "start with Windows"
void setAutostart(bool on);
bool devTools();                 // started with --devtools
const std::wstring& pagePath();  // --page <file>: a page on disk to show; empty = the built-in one
void quit();
void showProblems(HWND owner);
void notify(const std::wstring& text);
std::wstring exeNameOf(HWND window);  // lower-case "game.exe", empty if unknown
std::vector<std::wstring> runningApps();  // programs with a window open right now, sorted

// The next key (with the modifiers held at that moment) is swallowed and posted to `target`
// as gui::UM_CAPTURED instead of being remapped. Null cancels.
void capture(HWND target);

}  // namespace app

// The window, whichever of the two is in use. main.cpp sends everything through here.
namespace ui {

void show();
void refresh();              // config or state changed
bool translate(MSG* msg);    // keyboard navigation inside the windows
void useClassic();           // the web window could not start: carry on with the classic one

}  // namespace ui

// The window as a web page in a WebView2 control (webui.cpp).
namespace webui {

bool show();     // false if WebView2 is not available on this PC
void refresh();
void close();    // lets go of the browser; the next show() starts it again

}  // namespace webui

// The classic Win32 window (gui.cpp): the fallback without WebView2, or with --classic.
namespace gui {

constexpr UINT UM_CAPTURED = WM_APP + 60;  // wParam: virtual key, lParam: modifier classes

void show();
void refresh();
bool translate(MSG* msg);

}  // namespace gui
