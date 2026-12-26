#!/usr/bin/env bash
# Builds this repository against the pinned outcome-lang.
#
#   tools/build.sh              the host (ol-desktop), ol-wasm and the compiler (ol)
#   tools/build.sh test         the tests, without the host's windows (any OS, no web view needed)
#   tools/build.sh TARGET...    those dune targets
#
# Needs OCaml 5 with dune, zarith, sqlite3 and digestif (opam), and for
# the host a C++ compiler and the OS's web view (README.md, "Building").
# OUTCOME_LANG=DIR takes outcome-lang from a clone in DIR instead of fetching it.
set -euo pipefail
cd "$(dirname "$0")/.."
tools/outcome-lang.sh
dune=(dune)
command -v dune >/dev/null || dune=(opam exec -- dune)
case "${1:-}" in
  "") export OL_DESKTOP=1; exec "${dune[@]}" build desktop/ol_desktop.exe desktop/ol_wasm.exe outcome-lang/runtime/bin/ol.exe ;;
  test) shift; exec "${dune[@]}" build @runtest "$@" ;;
  *) exec "${dune[@]}" build "$@" ;;
esac
