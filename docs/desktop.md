# Desktop Applications (`ol-desktop`)

Outcome Lang can compile and package native desktop applications that run on **Windows (WebView2)**, **macOS (WKWebView)**, and **Linux (WebKitGTK)** with zero Electron overhead.

An OL desktop app is built from the exact same declarative model as an OL web app:
- State, invariants, keys, provenance rules, and page rendering live in `.ol` files and are proved at compile time by `ol build`.
- What is proved is the program: its rules, and the core that runs its ticks. The host around it (windows, processes, files, the page's scripts; `desktop/`) is ordinary code, tested and not proved.
- `ol-desktop` executes ticks on the extracted core (or precompiled Wasm when linked with Wasmtime), diffs the DOM via `ol-dom.js`, persists verified state locally, and bridges native OS features declaratively through [`std/desktop.ol`](../std/desktop.ol).

## Quick Start

Build `ol-desktop` and the `ol` that goes with it first: [README, "Building"](../README.md#building). Newer `outcome-lang` compilers have no `ol build` for desktop apps.

### 1. Build a `.olapp` bundle

```sh
ol build examples/desktop/notes.ol notes.olapp --strict
```

A `.olapp` file is portable across operating systems — it contains the compiled program, its proved metadata, HTML shell, optional app icon, and optional terminal model.

### 2. Run the app natively

```sh
ol-desktop notes.olapp
```

Useful development flags:
- `--watch` — reload the `.olapp` automatically whenever you rebuild it, preserving state across reloads.
- `--data DIR` — store state, scrollback, and logs in a custom directory.
- `--fresh` — start from initial facts instead of loading saved state.
- `--debug` — enable WebView developer tools.
- `--render-json FILE` — render the initial page facts to JSON without opening a GUI window (useful for automated UI tests).

### 3. Package as a standalone application

```sh
# Windows standalone executable (stamps app icon + GUI subsystem, copies required DLLs)
ol-desktop myapp.olapp --package MyApp.exe

# macOS .app bundle (Info.plist, .icns icon, copies dylibs beside executable)
ol-desktop myapp.olapp --package MyApp.app \
  --bundle-id com.example.myapp \
  --app-version 1.0.0 \
  --min-macos 13.0

# Linux standalone binary
ol-desktop myapp.olapp --package myapp
```

Add `--wasm` to pre-export WebAssembly modules alongside the packaged app (used automatically when `ol-desktop` is built with Wasmtime), or `--host PATH` to cross-package with a host binary built for another OS.

## Authoring a Desktop App

Declare the desktop header and import [`std/desktop.ol`](../std/desktop.ol):

```ol
desktop "My App" page "shell.html" icon "icon.png".
use "std/desktop.ol".
```

For frameless windows (custom titlebar drawn by your OL page), include in `shell.html`:

```html
<meta name="ol-window" content="frameless">
```

### Declarative OS Capabilities

Your OL rules reach the operating system through typed relations. These are the main ones; [`std/desktop.ol`](../std/desktop.ol) describes them all. The page's own scripts reach the host too, through `olhost` (a terminal widget's input, for one): "What a page can do", below.

| Capability | What the app gives | What comes back | Notes |
| --- | --- | --- | --- |
| **Windows** | `window(id, title)`, `raise_window(rid, id)` | `viewer(rid, id)`, `window_closed(rid, id)` | A window is open while its fact is there; each draws the page its `viewer` derives. |
| **Terminals** | `pty(id, cmd, cwd)`, `pty_write(rid, id, text)` | `pty_exit(rid, id, code)`, `pty_title(rid, id, title)`, `pty_output(rid, id)`, ... | A process runs while its fact is there. What it prints goes to the page, or to a terminal program (`terminal "std/term.ol".`), not through the app's ticks. |
| **Commands** | `exec(rid, id, cmd, cwd)`, `exec_input(rid, id, cmd, cwd, stdin)`, `exec_batch(...)`, `pipe(...)` | `exec_done(rid, id, code, out)`, `exec_batch_done(...)`, `piped(...)` | Run to completion; at most 4 MB of output is kept. |
| **Files** | `read_file(rid, id, path)`, `read_text(...)`, `write_text(rid, id, path, text)` | `file_read(rid, id, code, text)`, `text_read(...)`, `text_written(rid, id, code, msg)` | Reads take at most 4 MB. `write_text` replaces a file at once; it keeps the file's permissions, and writes the file a link leads to. |
| **Folder picker** | `pick_folder(rid, key, title)` | `folder_picked(rid, key, path)` | The system's own dialog; `""` when cancelled. |
| **Notifications** | `notify(rid, key, title, body)` | `notice_clicked(rid, key)` | |
| **Browser, file manager** | `open_url(rid, url)`, `reveal(rid, path)` | | `open_url` takes `http` and `https` only. |
| **Web pages** | `browser(id, url)` | `browser_closed(rid, id)` | A window of the app's own that goes where the user goes; the page in it has no access to the app. |
| **Command line** | `cli_reply(rid, conn, text)` | `cli(rid, conn, words)` | `MyApp cli WORDS...` asks the running app. A client has 5 seconds to send its request, which starts with the token in the app's data directory. |

Commands and terminals run as a command line, with the rights of the user: `cmd` is as powerful as what the app puts in it. Their programs are looked up on `PATH`, not in the folder the app was started in.

### What a page can do

An app's window keeps the app's page. A link to a web address opens in the system's browser, a link to a place in the page (`#there`) scrolls to it, and every other way to another page (another scheme, a form, a script, a dropped file, a new window) does nothing. Reloading loads the app's page again. A web page can be shown in an `<iframe>`, or in a window of its own (`browser`).

Only the app's own page can call the host. Each window has a random key, given to that page alone, and a call without it is refused (`ol-desktop` says so once on standard error). `oldesk.js` adds the key, so a page's own widgets call `olhost` and the host's functions as before.

A page or a frame cannot read the clipboard with JavaScript (`navigator.clipboard.readText`, `execCommand("paste")`). What the user pastes reaches it as usual, and a terminal drawn by a terminal program is pasted to by the host. Text pasted in such a terminal loses its control characters, except tabs and line ends.

### What a program in a terminal can do

- What it reports to the app (`pty_notify`, `pty_progress`, `pty_status`) becomes a tick each, 20 at once and 10 a second after that, for each kind and process. Beyond that only the latest waits its turn (of a status, the latest for each record).
- A program that prints faster than its terminal is drawn waits: at most 256 KB of its output is kept ahead. The windows stay in use meanwhile, and `pty_exit` comes once its last output is drawn.
- What is written to a program that does not read waits for it, up to 16 MB; more is left out, and `ol-desktop` says so on standard error.

## Persistence & Safety

- State is persisted automatically to the app's data directory after every state-changing tick.
- On startup, saved state is checked against the app's proved invariants and keys. If a corrupted or incompatible state file cannot satisfy the current contracts, `ol-desktop` sets it aside cleanly and starts from `init` facts rather than violating an invariant.
- When the last window closes, `ol-desktop` flushes terminal buffers, saves state, and ends the processes of its terminals (on macOS and Linux, one that does not end when asked to is killed after a moment). Commands (`exec`) that are still running go on.

## Self-Testing Without a Display

Verify the native host shims (PTYs, child commands, event queue, environment, CLI bridge, icon stamping) headlessly in CI:

```sh
ol-desktop --selftest
```
