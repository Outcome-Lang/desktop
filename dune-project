(lang dune 3.17)

(name outcome-lang-desktop)

(package
 (name outcome-lang-desktop)
 (synopsis "The native desktop host of Outcome Lang apps (ol-desktop)")
 (allow_empty)
 (depends
  (ocaml (>= 5.0))
  (dune (>= 3.17))
  zarith
  sqlite3
  digestif))

; the pinned outcome-lang's own (its compiler, ol; ./outcome-lang)
(package
 (name outcome-lang)
 (synopsis "The pinned outcome-lang, built from its copy in this tree")
 (allow_empty))
