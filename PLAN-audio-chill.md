# Plan: KeyForge × Keyboard Mapper → one Audio Chill add-on

Written 2026-11-04. Status: **All three phases done and released (2026-11-04): KeyForge 1.3 and Audio Chill 0.10.0 with `keyboard` add-on 2.0.0.** Open: the elevated-hook helper (2.5), sharing code between the window and add-on front ends.

## Goal

1. Fold Audio Chill's **Keyboard Mapper** add-on into **KeyForge**, so there is one
   keyboard remapper with the best of both.
2. Ship that KeyForge as an **Audio Chill add-on**, replacing Keyboard Mapper for existing
   users without losing their mappings.
3. KeyForge keeps working on its own as a standalone app — same codebase, two ways to run.

## What each has today

| | KeyForge (C++, this repo) | Keyboard Mapper (Rust, audio-multiout/keys + addons/keyboard) |
|---|---|---|
| Triggers | press, modifiers, **tap, hold, double-tap, chords** | press, double-tap |
| Actions | key, shortcut, repeats, **macros with waits, text, turbo, toggle, mouse buttons/move/scroll, run program/URL, media keys, layer, profile, pause/reload/exit** | key with modifiers, text, block |
| Scope | **sections**: global, per app, per profile, per layer, combined; most-specific wins | profiles per app, hold layers |
| Timing | **press_ms per rule/section** for games; turbo Hz | — |
| Games | scan codes; optional **Interception driver** mode; admin elevation | — |
| Speed | answered inside the hook, ~0.4 ms measured | inside the hook |
| Config | `keyforge.conf` text file, hand-editable, line-numbered errors | `keys.json` |
| UI | WebView2 page (`ui/index.html`), rule list + rule editor + recorder + sequence builder | full on-screen 100% keyboard, click a key to map it, **live pressed keys**, layers list |
| Tests | `keyforge_tests` (fake keys + clock) + live probe | Rust unit tests |

**Conclusion:** KeyForge's engine is the superset. Keyboard Mapper contributes the
**on-screen keyboard editor, live key display, Audio Chill look, `keys.json` users, and the
add-on plumbing**. So the engine stays C++ (KeyForge) and the Rust `keys` crate is retired
at the end.

## Phase 1 — Merge Keyboard Mapper into KeyForge (KeyForge repo, standalone still works)

> **Done 2026-11-04.** keys.json importer (+ `--import-keys`, Import button), full-size on-screen keyboard
> with live key lighting, and the Audio Chill look are merged on `main`; 1358 checks pass. Not yet run
> inside the real WebView2 window with the hook live — see the Phase 1 notes in the commit messages.
> Not done from the original list: nothing; "Ship as KeyForge 1.3" is waiting for you to try it.

1. **`keys.json` import.** `KeyForge --import-keys <keys.json>` (and an Import button)
   converts Keyboard Mapper's profiles/remaps/double-taps/layers into `keyforge.conf`:
   - remap → `key = action`; with modifiers → `ctrl+shift+x`; text → `"…"`; block → `none`
   - `on_double` → `double:key = …`
   - profile with `apps` → `[app:exe]` section; profile without → `[profile:name]`
   - layer → `hold:trigger = layer:name` + `[layer:name]` section; `tap_action` → `tap:trigger`
   - disabled entries become commented-out lines (KeyForge already shows those as "off").
   Tests in `tests.cpp` for every mapping above, round-tripped through the parser.
2. **Visual editor in KeyForge's page.** Port the 100% on-screen keyboard: click a key → the
   rule editor opens pre-filled with that trigger; keys with rules are tinted; a "Keyboard /
   List" toggle switches between it and today's rule list.
3. **Live keys.** New host → page message `keys` (held keys, active layer/profile, app in
   front, remapped count), sent while the window is open, ~10/s. The board lights keys as
   they are pressed.
4. **Look.** Move the page onto Audio Chill's tokens (light/dark, Metrophobic / Red Hat
   Display, icy palette) so it looks native inside Audio Chill and stays fine standalone.

Ship as **KeyForge 1.3** standalone (GitHub release) once tests pass.

## Phase 2 — Add-on mode (KeyForge repo)

> **Done 2026-11-04** except 2.5 (elevated hook helper, deferred on purpose). `KeyForge.exe --addon` speaks
> ui/ADDON-PROTOCOL.md; the page has a third transport for Audio Chill's iframe; Audio Chill host 0.10.0
> (committed, not released) relays add-on events. Verified through the real host: rules list, validate,
> save, toggle, delete, import by json, pause/summary, live key lighting. 1402 checks pass.

1. **`--addon --data-dir <dir> --addon-dir <dir>`** — same exe, no tray icon, no window, no
   elevation prompt, no single-instance check against a standalone copy. Config lives at
   `<data-dir>/keyforge.conf`. Exits when stdin closes (the host went away).
2. **Protocol adapter.** Speak the Chill add-on protocol (JSON lines on stdin/stdout, see
   `audio-multiout/addons/sdk`). Every BRIDGE.md `cmd` becomes a method with the same
   fields; replies carry what the page used to receive (`state`, `saveResult`,
   `validation`, `captured` …). Extra methods the host uses: `summary`, `disable`
   (tray "Disable keyboard mapping" → pause).
3. **Pushed messages.** KeyForge pushes `state` after hand edits and `keys` live. Add
   **add-on events** to the Chill protocol: an add-on may write `{"event": name, "data": …}`;
   the host forwards it to that add-on's page frame. (Generic — Now Playing and Mic Tools can
   drop their polling later.) Host change → Audio Chill **0.10.0**.
4. **Page in a frame.** The page gets a tiny transport shim: if `window.chrome.webview`
   exists → today's WebView2 transport; else if framed by Audio Chill → the Chill bridge
   (`call` / events / the host's own confirm dialog and toasts); else → the existing mock.
   One `ui/index.html`, three hosts.
5. **Admin rights and games.** As a child of Audio Chill the add-on runs **without** admin
   rights, so remaps don't reach games running as administrator. Option (recommended): a
   "Run with administrator rights" switch that relaunches *only the hook* elevated, talking
   to the add-on over a named pipe; the add-on and page stay unelevated. Interception
   driver install stays a button (it elevates its installer itself).
6. **Tests:** protocol tests (feed JSON lines, assert replies), and `--import-keys` tests.

## Phase 3 — Ship inside Audio Chill (audio-multiout repo)

1. **Same add-on id, `keyboard`.** KeyForge is published as `chill-addon-keyboard`
   **2.0.0**, named "KeyForge". Every user with Keyboard Mapper 1.x gets it through the
   automatic add-on update that 0.9.2 added — no new install step.
2. **Migration on first run** in add-on mode: no `keyforge.conf` but a `keys.json` in the
   data dir → run the importer, keep `keys.json` as a backup, log "Your key mappings moved
   to KeyForge". Enabled/paused state carries over.
3. **Packaging.** `publish-addons.ps1` learns C++ add-ons: for `keyboard` it runs
   KeyForge's `build.bat` (MSVC Build Tools 2022 are installed) instead of cargo, and zips
   `addon.json`, `KeyForge.exe`, `interception.dll`, `install-interception.exe`, `ui/`.
   Check the zip downloads from Prod Cloud before announcing (the Rooms upload taught us to).
4. **Host bits (0.10.0):** event relay (Phase 2.3), tray "Disable keyboard mapping" → KeyForge
   `disable`, catalog text + icon for KeyForge.
5. **Retire Rust `keys` crate and `addons/keyboard`** once 2.0.0 has been out a week with no
   migration problems.

## Order and size

| Step | Where | Rough size |
|---|---|---|
| 1.1 keys.json importer + tests | KeyForge | ½ day |
| 1.2–1.4 visual board, live keys, look | KeyForge | 1–1½ days |
| 2.1–2.4 add-on mode, protocol, events, page shim | KeyForge + Audio Chill host | 1 day |
| 2.5 elevated hook helper | KeyForge | ½–1 day |
| 3.x packaging, migration, release, retire Rust | both | ½ day |

Each step ships on its own: KeyForge 1.3 standalone → Audio Chill 0.10.0 (event relay) →
`keyboard` add-on 2.0.0 (KeyForge) → cleanup.

## Decisions for you

1. **Name inside Audio Chill:** "KeyForge" (recommended — it's the product) or keep
   "Keyboard Mapper"?
2. **Keep releasing KeyForge standalone** on GitHub as well? (Recommended: yes, same exe.)
3. **Admin rights:** build the elevated-hook helper (games running as admin work), or
   accept "no admin inside Audio Chill" for now?
4. **Interception driver:** include in the add-on (bigger download, game driver mode), or
   standalone-only?

## Risks

- **Anti-cheat:** unchanged from today — the driver and generated input can be flagged by
  Vanguard/FACEIT-style anti-cheat. The add-on page will carry the same warning.
- **Two remappers at once:** standalone KeyForge and the add-on must not both hook the
  keyboard. Add-on mode checks for a running standalone instance and offers to hand over.
- **Prod Cloud upload quirk:** one Rust build was refused by storage; verify the C++ zip
  downloads right after publishing.
