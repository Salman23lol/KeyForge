#pragma once
#include <windows.h>

#include <memory>
#include <string>

#include "config.h"

// What the window (gui.cpp) needs from the shell (main.cpp). UI thread only.
namespace app {

const std::wstring& confPath();
std::shared_ptr<const kf::Config> config();
bool paused();
int profile();
HICON icon();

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
void showProblems(HWND owner);
void notify(const std::wstring& text);
std::wstring exeNameOf(HWND window);  // lower-case "game.exe", empty if unknown

// The next key (with the modifiers held at that moment) is swallowed and posted to `target`
// as gui::UM_CAPTURED instead of being remapped. Null cancels.
void capture(HWND target);

}  // namespace app

namespace gui {

constexpr UINT UM_CAPTURED = WM_APP + 60;  // wParam: virtual key, lParam: modifier classes

void show();
void refresh();              // config or state changed
bool translate(MSG* msg);    // keyboard navigation inside the windows

}  // namespace gui
