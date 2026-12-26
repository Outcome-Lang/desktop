// The app of the checks of the host's windows (window_checks.ml): its page
// plays the part the checker's server names, and shows what is said to it.
desktop "windows" page "shell.html".
use "std/desktop.ol".

state said(text: str) { key (). keep. init (""). }
update said(v) :- widget(_, _, _, "say", v).

// a browser window, which goes where it likes
state shown(url: str) { key (). keep. init (""). }
update shown(u) :- widget(_, _, _, "browse", u).
browser(1, u) :- shown(u), u != "".

page {
  <div #box[0]>
    {for said(t)}<p #there[0]>{t}</p>{/for}
  </div>
}
