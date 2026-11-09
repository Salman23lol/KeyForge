@echo off
rem Builds bin\KeyForge.exe and bin\keyforge_tests.exe.   Usage: build [test]
setlocal
cd /d "%~dp0"

for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
if not defined VS (
    echo Could not find the MSVC build tools. Install "Desktop development with C++".
    exit /b 1
)
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1 || exit /b 1

if not exist bin mkdir bin
if not exist obj\app mkdir obj\app
if not exist obj\tests mkdir obj\tests

set CFLAGS=/nologo /std:c++20 /EHsc /W4 /utf-8 /O2 /MT /DUNICODE /D_UNICODE /DNOMINMAX /DWIN32_LEAN_AND_MEAN
set CORE=src\keys.cpp src\config.cpp src\confdoc.cpp src\json.cpp src\executor.cpp src\engine.cpp src\importkeys.cpp
set LIBS=user32.lib shell32.lib gdi32.lib advapi32.lib winmm.lib comctl32.lib comdlg32.lib uxtheme.lib wtsapi32.lib
rem The window is a web page in a WebView2 control. Its loader is linked in, so no DLL ships.
set WEBVIEW=ole32.lib shlwapi.lib dwmapi.lib version.lib third_party\webview2\WebView2LoaderStatic.lib

rem The page is built into the exe. Without ui\index.html a placeholder page is used instead.
set PAGE=
if exist ui\index.html set PAGE=/dKF_UI_PAGE
rc /nologo %PAGE% /foobj\app\keyforge.res src\keyforge.rc || exit /b 1

cl %CFLAGS% /GL /Ithird_party\webview2 /Foobj\app\ /Febin\KeyForge.exe %CORE% src\winoutput.cpp src\gui.cpp ^
    src\webui.cpp src\addon.cpp src\main.cpp obj\app\keyforge.res ^
    /link /LTCG /SUBSYSTEM:WINDOWS /MANIFEST:EMBED /MANIFESTINPUT:app.manifest %LIBS% %WEBVIEW% || exit /b 1

cl %CFLAGS% /Foobj\tests\ /Febin\keyforge_tests.exe %CORE% src\tests.cpp src\addon.cpp ^
    /link /SUBSYSTEM:CONSOLE %LIBS% || exit /b 1

rem The optional game driver (Interception): its library and installer ship next to the exe.
copy /y third_party\interception\interception.dll bin\ >nul
copy /y third_party\interception\install-interception.exe bin\ >nul

if /i "%~1"=="test" bin\keyforge_tests.exe
