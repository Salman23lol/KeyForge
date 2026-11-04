# UI bridge

The KeyForge window is one HTML file (`ui/index.html`) shown in a WebView2 control. The page
and the C++ host talk only through the messages below. The page never touches the disk or
the network.

## Transport

- Page to host: `window.chrome.webview.postMessage(JSON.stringify(msg))`. Every message is a
  flat JSON object: a string `cmd` plus string, number or boolean fields. No nesting.
- Host to page: `PostWebMessageAsJson`; the page listens with
  `window.chrome.webview.addEventListener('message', e => handle(e.data))`. Every message is
  an object with a string `type`.
- When `window.chrome.webview` is missing (the file opened in a normal browser), the page
  must run against a built-in mock host with sample data, so it can be developed and
  screenshotted without the app.

## Page to host

| cmd | fields | host does |
| --- | --- | --- |
| `ready` | | sends `state` |
| `toggleRule` | `id`, `enabled` | switches the rule on or off, sends `state` |
| `saveRule` | `req`, `id` (-1 = new), `section`, `trigger`, `action`, `note` | validates; on success writes it and sends `saveResult` then `state`; on failure only `saveResult` |
| `validate` | `req`, `section`, `trigger`, `action` | sends `validation` |
| `deleteRule` | `id` | removes it, sends `state` |
| `duplicateRule` | `id` | adds a switched-off copy below it, sends `state` |
| `togglePause` | | pauses or resumes, sends `state` |
| `setProfile` | `index` | switches profile, sends `state` |
| `setSetting` | `key`, `value` (string) | writes one `[settings]` value, sends `state` |
| `record` | | the next key press is captured instead of remapped; sends `captured` |
| `cancelRecord` | | stops capturing |
| `watchKeys` | `on` | `true`: sends one `keys` message now, then again about every 100 ms while something in it changes. `false`: stops. Off by default, and off again whenever the page loads; the host runs no timer and sends nothing while nobody watches |
| `browseProgram` | | shows a file picker; sends `browsed` |
| `setAutostart` | `on` | sets "start with Windows", sends `state` |
| `installDriver` | | install or remove the game driver (the host asks for confirmation itself) |
| `restartAdmin` | | restarts KeyForge as administrator |
| `openConfigFile` | | opens keyforge.conf in Notepad |
| `openFolder` | | opens the folder holding keyforge.conf |
| `exit` | | quits KeyForge |
| `importKeys` | | shows a file picker, converts a Keyboard Mapper `keys.json` into rules and applies it; answers `imported`, then `state` |
| `watchKeys` | `on` | starts or stops the live `keys` reports |

`id` is the rule's `id` from the latest `state`. Ids change whenever `state` is sent, so the
page must not keep one across a `state` message.

## Host to page

### `state`

Sent after `ready` and after anything changes, including edits made to the file by hand.

```json
{
  "type": "state",
  "version": "1.2",
  "paused": false,
  "elevated": true,
  "autostart": false,
  "driver": "on | missing | unavailable",
  "profile": 0,
  "profiles": ["default", "gaming"],
  "errors": ["line 12: unknown key \"foo\""],
  "settings": {
    "tap_ms": 200, "double_ms": 250, "chord_ms": 40, "press_ms": 40, "turbo_hz": 20,
    "notifications": true, "use_driver": true, "process_injected": false,
    "start_profile": "default"
  },
  "sections": ["global", "app:notepad.exe", "layer:nav"],
  "apps": ["chrome.exe", "code.exe"],
  "rules": [
    {
      "id": 31, "enabled": true, "section": "global",
      "trigger": "up", "action": "down down", "note": "one press becomes two presses",
      "triggerText": "Up", "actionText": "Press Down 2 times", "whereText": "Everywhere"
    }
  ]
}
```

- `driver`: `on` = keys go through the driver; `missing` = it can be installed;
  `unavailable` = the installer was not shipped, so offer nothing.
- `section` is the config section name: `global`, or parts joined by spaces out of
  `app:<exe>`, `profile:<name>`, `layer:<name>`, `press:<ms>`.
- `trigger` and `action` are in the config file's own syntax (see README.md, "Rules").
  `triggerText`, `actionText` and `whereText` are ready-made descriptions for the list.
- `apps` are the programs with a window open right now, for the "only in" picker.

### Others

| type | fields | meaning |
| --- | --- | --- |
| `saveResult` | `req`, `ok`, `error` | answer to `saveRule`; `error` is a sentence for the user |
| `validation` | `req`, `error` | answer to `validate`; empty `error` = valid |
| `captured` | `keys`, `key`, `mods` | answer to `record`: `keys` is `ctrl+shift+f5`, `key` is `f5`, `mods` is `ctrl+shift` (may be empty) |
| `browsed` | `path` | answer to `browseProgram`; empty if cancelled |
| `toast` | `text`, `kind` (`info` or `warn`) | a short notice to show |
| `imported` | `ok`, `summary`, `notes` (array of strings), `error` | answer to `importKeys`; the page shows them in a dialog. An empty `summary`, `notes` and `error` with `ok:false` is read as a cancelled picker and shows nothing |
| `keys` | `held` (config key names, e.g. `["ctrl","k"]`), `layers`, `profile`, `app`, `remapped`, `seen`, `paused` | live key state; sent only while `watchKeys` is on (every ~100 ms or on change) |

### `keys`

Live key state, only while the page has sent `watchKeys` with `on: true`. One message straight
away, then at most every 100 ms and only when something in it differs from the last one sent.
It is not sent while the window is minimized.

```json
{ "type": "keys", "held": ["lctrl", "k"], "layers": ["nav"], "profile": "default",
  "app": "chrome.exe", "remapped": 123, "seen": 456, "paused": false }
```

- `held`: the keys physically down, as the hook saw them before any rule acted. Names are the
  config file's key names (`lctrl`, `k`, `f5`, `capslock`, `vk07` for unnamed keys), which
  `captured.key` also uses. Modifiers come first, the rest in key-code order. Note that a
  modifier is always reported by side (`lctrl`, `rshift`), never as plain `ctrl`.
- `layers`: names of the layers that are on now, in config order (empty when none).
- `profile`: the active profile's name. `app`: the foreground program's lower-case exe name,
  empty if unknown.
- `seen`: key events the keyboard hook has handed to the engine since KeyForge started (presses,
  releases and auto-repeats). If it does not move while keys are pressed, the hook is not
  getting keys (an elevated window in front, or a dead hook).
- `remapped`: how many of those events KeyForge swallowed or replaced. A key held back
  while KeyForge decides between tap, hold and chord also counts. Both counters are plain
  numbers that only go up.
- Keys that KeyForge sends itself, or that other programs inject, are not in `held` or in the counters
  (unless `process_injected` is on).

## Action syntax the page builds

The rule editor writes `action` itself, so it must produce and read back this syntax
(full details in README.md):

```
esc                     key, held as long as the trigger is held
ctrl+shift+t            shortcut
down*3                  key pressed several times
"some text"             typed text (\" and \\ escaped)
wait:50                 pause, milliseconds
down:lshift  up:lshift  press / release half of a key
click rclick mclick     mouse buttons (work like keys)
move:10,-5  scroll:-3  hscroll:2
run:C:\path\app.exe     open a program, file or URL; quote it when it has spaces, and
run:"C:\\My Apps\\a.exe"  double the backslashes inside quotes
layer:nav  profile:gaming  do:pause  do:reload  do:exit  none
turbo: x   turbo@30: x  repeat while held
toggle: w               hold until pressed again (also before turbo: and layer:)
press:80 down down      rule-level prefix: each generated press held 80 ms, 80 ms apart
```

Steps are separated by spaces. A step-by-step macro is just a sequence of them, and
"press K and hold it for N ms" is written `down:K wait:N up:K`.

Triggers: `up`, `ctrl+alt+up`, `tap:capslock`, `hold:capslock`, `double:rshift`, `j&k`.

## Page-side conventions

- The window has a Keyboard / List toggle on the Rules tab. While the Keyboard view is open the
  page sends `watchKeys` `on:true`; it sends `on:false` when the view closes, the tab changes, the
  document is hidden or the page unloads. A host should also stop reporting when the window hides.
- `held` may use the generic modifier names (`ctrl`, `shift`, `alt`, `win`); the page lights both
  the left and right key for those, and the exact `lctrl`/`rshift`-style names light one.
- If `seen` stays 0 for about 4 seconds while the window has focus, the page shows a hint.
- Theme: follows `prefers-color-scheme`; the bar button and Settings save a manual choice in
  `localStorage` (`keyforge-theme`); the Keyboard/List choice is saved as `keyforge-mode`.
- Mock host (no `window.chrome.webview`): simulates `keys` and `importKeys`. Preview parameters
  are listed above `bootHooks()` in index.html: `?kbd`, `?list`, `?sel=f1`, `?held=ctrl,k`,
  `?nokeys`, `?import`, `?importfail`, `?theme=light|dark`.
