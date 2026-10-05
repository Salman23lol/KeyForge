#pragma once

// Written next to the exe as keyforge.conf on first run. Every example is commented out
// except the pause hotkey, so a fresh install changes nothing until the user opts in.
// The tests un-comment every "# rule" line and check that the result still parses cleanly.
static const char kDefaultConfig[] = R"KF(# KeyForge configuration
#
# Each rule is one line:
#
#     trigger = action
#
# Saving this file applies it immediately. Lines starting with # are ignored;
# delete the "# " in front of an example to switch it on.

[settings]
tap_ms = 200              # holding a key longer than this counts as a hold
double_ms = 250           # longest gap between the two presses of a double-tap
chord_ms = 40             # how close together the keys of a chord must be pressed
press_ms = 40             # how long each generated key press is held; games miss shorter ones
turbo_hz = 20             # default turbo speed, in presses per second
start_profile = default
notifications = true
use_driver = true         # send keys through the game driver whenever it is installed

[global]
ctrl+alt+f12 = do:pause   # panic switch: turns every other rule off, and back on

# ---- Remapping ----
# capslock = esc                    # one key becomes another; holding it works too
# up = down down                    # one press becomes two presses
# pgdn = down*5                     # the same, written shorter
# f1 = ctrl+shift+t                 # a key becomes a shortcut
# f3 = a wait:50 b wait:50 c        # a macro with pauses, in milliseconds
# f2 = "me@example.com"             # type text
# rwin = none                       # disable a key
# ctrl+h = left                     # a shortcut becomes a key

# ---- Tap, hold, double-tap ----
# tap:capslock = esc                # a quick press sends Esc...
# hold:capslock = layer:nav         # ...holding it switches on the "nav" layer below
# double:rshift = capslock          # two quick presses

# ---- Chords: keys pressed together ----
# j&k = esc

# ---- Turbo and toggle ----
# f6 = turbo: click                 # click repeatedly while F6 is held
# f7 = turbo@30: space              # 30 presses per second
# f8 = toggle: w                    # press once to hold W, again to let go
# f9 = toggle: turbo@15: click      # auto-clicker with an on/off switch

# ---- Mouse ----
# ralt = click                      # also: rclick, mclick, xbutton1, xbutton2
# f10 = scroll:-3                   # scroll down three notches (hscroll: for sideways)
# f11 = turbo@120: move:0,-6        # move the pointer up while held

# ---- Programs, volume, media ----
# ctrl+alt+n = run:notepad.exe
# ctrl+alt+g = run:"https://github.com"
# ctrl+alt+up = volumeup            # also: volumedown, mute, playpause, nexttrack, prevtrack

# ---- KeyForge itself ----
# ctrl+alt+r = do:reload            # also: do:pause, do:exit
# ctrl+alt+1 = profile:default
# ctrl+alt+2 = profile:gaming

# ---- Layers: rules that only exist while a layer is on ----
# [layer:nav]
# i = up
# k = down
# j = left
# l = right

# ---- Rules for a single program ----
# [app:notepad.exe]
# f5 = "Sent from Notepad"

# ---- Profiles: sets of rules you switch between from the tray icon ----
# [profile:gaming]
# lwin = none

# ---- Games ----
# Games check the keyboard once per frame, so a press shorter than a frame is invisible.
# press_ms above already allows for that. If one game still misses presses, give it more:
# press:80 holds every generated press for 80 ms and leaves 80 ms between presses.
# [profile:gaming app:yourgame.exe press:80]
# up = down down
)KF";
