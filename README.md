# outcome-lang-desktop

Native desktop host (`ol-desktop`), terminal emulator standard library (`std/term.ol`), syntax highlighter (`std/highlight.ol`), desktop event fuzzer (`fuzz.ml`), and experimental OL CSS/layout renderer (`olr`) extracted from [`outcome-lang`](https://github.com/outcome-lang/outcome-lang) at commit `cc5247a`.

## Why this is a separate repository

The core [`outcome-lang`](https://github.com/outcome-lang/outcome-lang) repository focuses strictly on the formally verified declarative language, proof checkers, incremental evaluator, HTTP/WebSocket server, and certified WebAssembly sandbox. Native WebView2/WebKit/WebKitGTK bindings, PTY shims, terminal emulation, and GUI rendering live here so they can evolve independently without weighing down the core language or release matrix.

## Layout

| Path | Contents |
| --- | --- |
| `desktop/` | `ol-desktop` C++/OCaml WebView host, PTY/CLI shims (`ol_shim`), `ol_desktop_engine`, `ol-wasm`, `oldesk.js` |
| `olr/`, `olrwasm/` | Experimental OL-in-OL HTML/CSS layout renderer and Wasm benchmark harness |
| `wasmrt/desktop_prims.ml` | Additional unproved Wasm primitives used by desktop/terminal workloads |
| `std/` | `desktop.ol`, `term.ol`, `highlight.ol` |
| `examples/desktop/` | Desktop notes application example |
| `fuzz/` | Desktop event sequence fuzzer (`fuzz.ml`) |
| `tests/` | Desktop page cache, Wasm bundle, terminal conformance (`term_conf/`), transient state, and fuzz checks; the host without windows (`host/`), and its windows (`window/`) |
| `outcome-lang.pin`, `tools/` | The `outcome-lang` commit this builds against, and the scripts that fetch it and build |
| `bench/` | Terminal/desktop benchmark drivers (`tbench`, `termbench`, `termdraw`) |
| `docs/desktop.md` | Desktop packaging and architecture guide |

## Building

This repository builds against one commit of `outcome-lang`, named in [`outcome-lang.pin`](outcome-lang.pin): its libraries, its compiler (`ol`) and its standard modules come from there. **It does not build against newer `outcome-lang` commits**: they no longer have what the host needs (`Olart.decode_app`, the page renderer `ol-dom.js`, and `ol build` for desktop apps). Build an app with the `ol` this repository builds, not a newer one.

```sh
opam install dune zarith sqlite3 digestif    # OCaml 5
tools/build.sh                               # ol-desktop, ol-wasm and ol
tools/build.sh test                          # the tests; no window opens, no web view needed
```

The first run fetches the pinned commit into `./outcome-lang` (`OUTCOME_LANG=DIR` takes it from a clone in `DIR` instead). The host also needs a C++ compiler and the system's web view:

- **Windows**: opam's mingw-w64 toolchain, in Git Bash; WebView2 comes with Windows. The WebView2 header is in `desktop/vendor`.
- **macOS**: the Xcode command line tools.
- **Linux**: `libwebkit2gtk-4.1-dev`.

With `WASMTIME_DIR` naming [Wasmtime's C API](https://github.com/bytecodealliance/wasmtime/releases) (48.0.12 is what CI uses; the pinned `outcome-lang` still names an older one, which has known security problems), `ol-desktop` also runs apps as WebAssembly. The checks of the real windows are apart, since they need the web view: `OL_DESKTOP=1 tools/build.sh @tests/window/windows` (on Windows they run on a desktop that is never shown).

## Status

Extracted from `outcome-lang@cc5247a`, and developed here since.

## License

MIT — see [LICENSE](LICENSE).
