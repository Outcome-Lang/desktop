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
| `tests/` | Desktop page cache, Wasm bundle, terminal conformance (`term_conf/`), transient state, and fuzz checks |
| `bench/` | Terminal/desktop benchmark drivers (`tbench`, `termbench`, `termdraw`) |
| `docs/desktop.md` | Desktop packaging and architecture guide |

## Status

Extracted verbatim from `outcome-lang@cc5247a`. Requires the core `outcome-lang` OCaml libraries (`oc_core`, `olart`, `olcodec`, `ollang`, `girwasm`, `wasmrt`) to build; wire this repository against an `outcome-lang` checkout or opam package when continuing desktop development.

## License

MIT — see [LICENSE](LICENSE).
