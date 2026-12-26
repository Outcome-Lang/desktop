// The app of the desktop host's regression checks (checks.ml): it keeps what
// the page tells it, so a check can read it back from the saved state.
desktop "audit" page "shell.html".
use "std/desktop.ol".

// a key beyond 2^53: 2^53 + 1
fn big() = 9007199254740993.

state last(kind: str, key: int) { key (). keep. init ("", 0). }
update last(k, n) :- click(_, k, n).

state said(text: str, bytes: int) { key (). keep. init ("", 0). }
update said(v, len(v)) :- widget(_, _, _, "say", v).

// files: what reading one gave
read_file(rid, 7, p) :- widget(rid, _, _, "read", p).
state got(code: int, bytes: int) { key (). keep. init (-1, 0). }
update got(c, len(t)) :- file_read(_, 7, c, t).
read_text(rid, 8, p) :- widget(rid, _, _, "readtext", p).
state got_text(code: int) { key (). keep. init (-1). }
update got_text(c) :- text_read(_, 8, c).

// a process, while it is wanted
state want(cmd: str) { key (). keep. init (""). }
update want(c) :- widget(_, _, _, "run", c).
pty(1, c, "") :- want(c), c != "".

page {
  <div #box[0]>
    <button #btn[big()]>go</button>
  </div>
}
