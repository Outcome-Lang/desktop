// The app of the checks of terminals drawn by std/term.ol (checks.ml,
// --terminals): it runs the command it is told to, and counts what the
// process asks of it.
desktop "terminals" page "shell.html".
terminal "std/term.ol".
use "std/desktop.ol".

state want(cmd: str) { key (). keep. init (""). }
update want(c) :- widget(_, _, _, "run", c).
pty(1, c, "") :- want(c), c != "".

state notes(n: int, last: str) { key (). keep. init (0, ""). }
update notes(n + 1, b) :- pty_notify(_, 1, _, b), notes(n, _).

state steps(n: int, pct: int) { key (). keep. init (0, 0). }
update steps(n + 1, p) :- pty_progress(_, 1, _, p), steps(n, _).

state ended(code: int, at_note: int) { key (). keep. init (-1, 0). }
update ended(c, n) :- pty_exit(_, 1, c), notes(n, _).

// a file written for the user
state doc(t: str) { key (). keep. init (""). }
update doc(t) :- widget(_, _, _, "text", t).
write_text(rid, 1, p, t) :- widget(rid, _, _, "write", p), doc(t).

page { <div #box[0]></div> }
