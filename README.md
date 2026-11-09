# KeyForge

A small, fast keyboard remapper for Windows, written in C++ on plain Win32. It sits in the
system tray, intercepts keys with a low-level keyboard hook before any program sees them,
and sends replacements with `SendInput`. One exe under 1 MB with no installer; in the tray
it uses a few MB of RAM, and its window is drawn by the WebView2 component that ships with
Windows.

## Run it

```
build.bat            build bin\KeyForge.exe and bin\keyforge_tests.exe
build.bat test       build, then run the tests
bin\KeyForge.exe     start it (an orange "K" appears in the tray)
```

Building needs the MSVC build tools ("Desktop development with C++").

Starting it opens the KeyForge window and puts an orange "K" in the tray. Closing the window
leaves KeyForge running; click the tray icon to bring the window back, right-click it to exit.

The window is a web page shown with the WebView2 runtime, which is part of Windows 11 and of
any up-to-date Windows 10. On a PC without it KeyForge falls back to its classic window,
which `KeyForge.exe --classic` also gives you. The runtime is only in use while the window is
open: closed to the tray, KeyForge is back to a couple of megabytes.

## The window

The window lists every rule with a checkbox. The bundled examples are all there, switched
off: tick one to use it. Find rules by trigger, action, app or note with the search field.
The only rule on by default is `ctrl+alt+f12`, which pauses and resumes KeyForge; the button
at the top does the same.

**Add rule** asks three things:

- **When I** - press, tap, hold or double-tap a key, or press several together. Click
  **Record** and press the key instead of typing its name.
- **KeyForge will** - send a key, press it several times, type text, repeat it while held,
  open a program, and so on. **Custom action** takes anything from the Actions table below.
- **Only in** - everywhere, or one program (running programs are in the list).
- **Press timing (ms)** - for repeated keys and custom sequences, leave blank to inherit the
  section setting, enter `0` for instant presses, or choose `1`-`1000` ms. Each value controls
  how long a generated key stays down and the gap before the next press.

Double-click a rule to edit it. Every change is saved straight away and applies immediately.

## The config file

The window is an editor for `keyforge.conf`, which sits next to the exe and can also be
edited by hand (**Open config file**). Saving it applies it straight away, and the window
follows. Mistakes are reported with the line number, and the rest of the file keeps working.
A commented-out rule line (`# up = down down`) is what the window shows as a switched-off rule.

## Rules

Each rule is one line, `trigger = action`. `#` starts a comment.

### Triggers

| Trigger | Fires when |
| --- | --- |
| `up` | the key is pressed |
| `ctrl+alt+up` | the key is pressed with those modifiers held (`ctrl`, `shift`, `alt`, `win`) |
| `tap:capslock` | the key is pressed and released quickly |
| `hold:capslock` | the key is held longer than `tap_ms`, or another key is pressed while it is down |
| `double:rshift` | the key is pressed twice quickly |
| `j&k` | the keys are pressed together (a chord, two or more keys) |

### Actions

| Action | What it does |
| --- | --- |
| `esc` | Becomes that key. Holding and releasing follow the real key. |
| `ctrl+shift+t` | Becomes that shortcut. |
| `down down` or `down*2` | Several presses, one after another. |
| `press:80 down*2` | Presses Down twice, holding each for 80 ms with an 80 ms gap. |
| `a wait:50 b` | A macro; `wait:` is in milliseconds. |
| `"some text"` | Types the text. `\n` is Enter, `\t` is Tab, `\"` is a quote. |
| `down:lshift` / `up:lshift` | Presses or releases a key without the other half. |
| `none` | Disables the key. |
| `turbo: x` / `turbo@30: x` | Repeats the action while the trigger is held, 30 times a second. |
| `toggle: w` | First press holds the key down, second press releases it. Also works in front of `turbo:` and `layer:`. |
| `click`, `rclick`, `mclick`, `xbutton1`, `xbutton2` | Mouse buttons. They work like keys, so `ctrl+click` and `click*2` are valid. |
| `move:10,-5` | Moves the pointer. |
| `scroll:-3` / `hscroll:2` | Scrolls by notches. |
| `run:notepad.exe` / `run:"https://example.com"` | Opens a program, file or URL. |
| `volumeup`, `volumedown`, `mute`, `playpause`, `nexttrack`, `prevtrack` | Volume and media keys. |
| `layer:nav` | Switches a layer on while the trigger is held. |
| `profile:gaming` | Switches profile. |
| `do:pause`, `do:reload`, `do:exit` | Controls KeyForge itself. |

A rule with a modifier in its trigger lifts that modifier while the action runs, so
`ctrl+h = left` sends a plain Left, not Ctrl+Left.

Holding a trigger repeats its action at the keyboard's own repeat rate when the action is
only key presses. Text, macros with waits and commands run once per press.

### Key names

Letters and digits as themselves; `f1`-`f24`; `esc enter tab space backspace delete insert
home end pgup pgdn up down left right capslock numlock scrolllock printscreen pausebreak apps`;
`lctrl rctrl lshift rshift lalt ralt lwin rwin`; `numpad0`-`numpad9 numpadadd numpadsub
numpadmul numpaddiv numpaddot`; `minus equals lbracket rbracket backslash semicolon quote
backtick comma period slash`. Any other key can be written by its virtual-key code in hex,
for example `vk5d`.

### Sections

A section header limits where the rules below it apply. Parts can be combined.

```
[global]                                  everywhere
[app:notepad.exe]                         only while that program has focus
[profile:gaming]                          only while that profile is selected
[layer:nav]                               only while that layer is on
[profile:gaming app:game.exe press:80]    all of them, plus slower presses (see Games)
```

When several rules match the same key, the most specific one wins: layer beats app, app
beats profile, profile beats global. Between equals, the one written last wins.

### Settings

```
[settings]
tap_ms = 200              holding a key longer than this counts as a hold
double_ms = 250           longest gap between the two presses of a double-tap
chord_ms = 40             how close together the keys of a chord must be pressed
press_ms = 40             how long each generated press is held, and the gap after it (0 = instant)
turbo_hz = 20             default turbo speed
start_profile = default
notifications = true
process_injected = false  also remap keys sent by other programs (remote desktop, on-screen keyboard)
```

## Games

Generated keys carry the hardware scan code as well as the virtual key, which is what games
reading the keyboard through DirectInput or raw input look at.

Four things to know:

- **Presses must outlast a frame.** Games check the keyboard once per frame, so a press that
  starts and ends between two checks never happened as far as the game is concerned.
  `press_ms = 40` (the default in a new config) holds each generated press for 40 ms and
  leaves 40 ms before the next. `keyforge_tests --gameprobe` measures this: with `press_ms = 0`
  a reader polling at 60 fps saw 0 of 20 generated presses, with 20 ms a 30 fps reader saw
  half, with 40 ms both saw all 20. For one game that needs more, put its rules in a section
  with `press:80`, or set a repeated/custom action's **Press timing (ms)** in the rule dialog.
  A rule-level value overrides both the section value and `press_ms`. Turbo is separate: it
  always holds the key for half of each repeat period.
- **Check the game uses the key.** Minecraft, for one, has nothing bound to the arrow keys
  by default, so `up = down down` changes nothing you can see there until Down is bound.
- **KeyForge asks for administrator rights when it starts.** Windows hides keystrokes aimed
  at an administrator window from ordinary programs, so without those rights KeyForge sees
  nothing in a game that runs as administrator. Say Yes to the prompt. Saying No still
  starts KeyForge, without them (the window then shows **Restart as administrator**);
  `KeyForge.exe --no-elevate` skips the prompt. With "Start with Windows" the prompt appears
  at sign-in. Programs opened by a `run:` rule inherit the administrator rights.
- **Anti-cheat.** Games with kernel anti-cheat can ignore generated input or treat it as
  cheating. KeyForge does nothing to hide what it sends. Check a game's rules before using
  it online.

### Driver mode

Windows marks everything a program sends with `SendInput` as generated, and a game can
choose to ignore generated keys. Driver mode gets around that: the keys are handed to the
[Interception](https://github.com/oblitum/Interception) keyboard driver and reach Windows as
if a real keyboard had produced them.

Click **Install game driver** in the window (or the tray menu), accept the administrator
prompt, and restart the PC. After that the status line reads "Driver mode" and nothing else
needs doing. `use_driver = false` in `[settings]` switches back to standard mode without
removing the driver; **Remove game driver** in the tray menu uninstalls it.

- `interception.dll` and `install-interception.exe` must sit next to `KeyForge.exe`.
- Typed text (`"..."`) and keys without a hardware scan code still go through `SendInput`.
- Only what KeyForge *sends* goes through the driver. The key you press is still hidden
  with the keyboard hook, which a game reading raw input can see past: with `up = down down`
  such a game receives your Up as well as the two Downs.
- Interception is free for non-commercial use (LGPL 3.0); see `third_party/interception`.
- Strict anti-cheat (Vanguard, FACEIT and similar) detects this driver and may refuse to
  start the game, or ban. Do not install it on a PC used for those games.

Driver mode has been built and its fallback tested, but it has not been run with the driver
installed.

## Coming from Audio Chill's Keyboard Mapper

KeyForge can take over the mappings you made in Audio Chill's Keyboard Mapper add-on.

- In the window, press **Import from Keyboard Mapper** and pick `keys.json` (the open dialog starts
  in Audio Chill's folder). The rules are added to `keyforge.conf` as one block marked
  `# ---- imported from Keyboard Mapper ----`; nothing you already have is rewritten.
- From a command line: `KeyForge.exe --import-keys keys.json [--config out.conf]` writes the
  converted file and prints what it did and what it had to skip (an existing output file is kept as `.bak`).
- Per-app profiles become `[app:exe]` sections, other profiles `[profile:name]`, layers
  `hold:key = layer:name` plus a `[layer:name]` section, double-taps `double:key`, and switched-off
  entries come across switched off.

The **Keyboard** view of the window is a full-size on-screen keyboard: click a key to see and
edit its rules, and while it is open the keys you press light up, with the active layers, profile
and program in a status line (`watchKeys` / `keys` in ui/BRIDGE.md).

## As an Audio Chill add-on

KeyForge also runs as the **KeyForge** add-on inside [Audio Chill](https://github.com/Salman23lol/audio-multiout-releases):
`KeyForge.exe --addon --data-dir <dir> --addon-dir <dir>` is the same engine without a tray icon or window,
driven over stdin/stdout (ui/ADDON-PROTOCOL.md). The page is the one in `ui/index.html`; inside Audio Chill it
takes the app's colours and fonts. Mappings made in Audio Chill's old Keyboard Mapper are converted on first run.
Inside Audio Chill the add-on runs without administrator rights, so it does not reach windows running as administrator.

## Speed

Rules without waits are answered inside the keyboard hook itself, on a time-critical thread,
and sent as one block so nothing can slip in between. `keyforge_tests --probe` measures a
real remap end to end (a key is injected, KeyForge swallows and replaces it, a second hook
sees the replacement): median 0.4 ms on the development machine, most of which is Windows
passing the event between processes.

## Layout

```
src/keys.*          key names and virtual-key codes
src/config.*        config parser; compiles actions down to a flat list of steps
src/engine.*        what each key event means: rule matching, tap/hold, chords, layers
src/executor.*      runs step lists, including timed macros and turbo
src/winoutput.*     SendInput
src/confdoc.*       keyforge.conf as editable text, for the window
src/json.*          the small JSON reader and writer the window's messages use
ui/index.html       the window: one web page, built into the exe (ui/BRIDGE.md: its messages)
src/webui.cpp       shows that page in a WebView2 control and answers its messages
src/keyforge.rc     puts ui/index.html into the exe
src/gui.cpp         the classic Win32 window and rule dialog (no WebView2, or --classic)
src/app.h           what the windows and main.cpp know about each other
src/main.cpp        hook, threads, tray icon, config reloading
src/tests.cpp       tests (fake keys, fake clock) and the live probe
third_party/        the WebView2 SDK (headers and static loader) and the Interception driver
```

Working on the page: `KeyForge.exe --page ui\index.html --devtools` shows the file from disk
instead of the built-in copy and leaves F12, Inspect and F5 (reload) switched on, so edits
show up without rebuilding. `--config <file>` points it at a copy of the config.

## Keyboard hook self-repair

Windows silently drops a low-level keyboard hook whose callback is ever too slow (common while logon or resume from sleep/hibernate keeps the machine busy). KeyForge now repairs this itself: it reinstalls the hook after resume, on session unlock/logon, whenever it is un-paused, and from a watchdog that notices keys being typed while the hook has stopped being called. Each repair is logged as `keyboard hook reinstalled (...)`.

