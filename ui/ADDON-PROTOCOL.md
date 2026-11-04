# KeyForge as an Audio Chill add-on: the protocol

KeyForge.exe started with `--addon --data-dir <dir> --addon-dir <dir>` is a *headless* KeyForge:
no tray icon, no window, no elevation prompt, no single-instance check against a standalone copy.
Its config is `<data-dir>/keyforge.conf`. It exits when stdin closes (Audio Chill went away).

## Transport: JSON lines on stdin/stdout (one JSON object per line, UTF-8)

Host -> add-on request:   {"id": 7, "method": "<name>", "params": {...} | null}
Add-on -> host reply:      {"id": 7, "result": <any>}   or   {"id": 7, "error": "a sentence for the user"}
Add-on -> host event:      {"event": "<name>", "data": {...}}     (NEW; unsolicited, at any time)

Nothing else may ever be written to stdout. Logs go to `<data-dir>/logs/addon-keyboard.log`.

## Methods

Every page->host `cmd` in ui/BRIDGE.md becomes a method of the same name; the request's
`params` are the command's fields (without `cmd`). Answers that BRIDGE.md sends as a separate
host->page message become the *reply's result* instead, with these exact shapes:

| method | params | result |
| --- | --- | --- |
| `ready` | – | the same object as BRIDGE.md's `state` message (without `type`) |
| `toggleRule` `deleteRule` `duplicateRule` `setSetting` `setProfile` `togglePause` `setAutostart` `installDriver` | as BRIDGE.md | the new state object |
| `saveRule` | as BRIDGE.md (incl. `req`) | `{"ok": bool, "error": "", "state": {...}}` |
| `validate` | as BRIDGE.md | `{"error": ""}` |
| `record` | – | `{"keys":"ctrl+shift+f5","key":"f5","mods":"ctrl+shift"}` once a key is pressed; `{"cancelled":true}` if `cancelRecord` arrives meanwhile. Takes up to 30 s, so the host allows long calls for this method. |
| `cancelRecord` | – | null |
| `browseProgram` | – | `{"path": ""}` (file picker is shown by the add-on process) |
| `importKeys` | `{"path": "<keys.json>"}` or `{"json": "<the keys.json text>"}` (the page sends `json` from an `<input type=file>` when framed; `json` wins if both are given) (the *page* cannot show a picker inside a frame, so the add-on is given a path; if `path` is empty the add-on shows its own picker as today) | `{"ok","summary","notes","error"}` and the new state under `state` |
| `watchKeys` | `{"on": bool}` | null; while on, the add-on sends `keys` events (below) |
| `openConfigFile` `openFolder` | – | null |
| `summary` | – | `{"running": true, "text": "12 rules active" | "Paused"}` (used by the Add-ons page) |
| `disable` | `{"on": bool}` | null — pause/resume mapping (the tray's "Disable keyboard mapping") |
| `restartAdmin` `exit` | – | error "not available inside Audio Chill" (the add-on is controlled by Audio Chill) |

Unknown method -> `{"id": n, "error": "unknown method <name>"}`.

## Events (add-on -> host -> page)

| event | data | when |
| --- | --- | --- |
| `state` | the state object | the config file changed on disk (hand edit, or any other cause), pause toggled by hotkey, profile changed by a rule |
| `keys` | `{held, layers, profile, app, remapped, seen, paused}` as in BRIDGE.md | only while `watchKeys` is on, ~10/s and only on change |
| `toast` | `{"text","kind":"info"|"warn"}` | things BRIDGE.md sent as `toast` |

## What stays the same

The rule engine, the hook, config parsing, `keyforge.conf`, `--config`, `--import-keys`, the
classic window and the standalone app are untouched. Add-on mode is a different front end on the
same core.
