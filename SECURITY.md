# Security

## Reporting a problem

Please do not open a public issue. Use **Report a vulnerability** in this repository's Security tab: only the maintainers see it. Say what an attacker can do, how to reproduce it, the commit, and the operating system. We aim to answer within 72 hours, and agree with you on when to publish.

A problem in the compiler, the proofs, the server or the Wasm host of [`outcome-lang`](https://github.com/Outcome-Lang) can be reported here as well; say so in the title.

Fixes go to the latest commit of `main` only.

## What the host holds

- An app's window keeps the app's own page, and only that page can call the host. Links to the web open in the system's browser.
- A page cannot read the clipboard by script, and text pasted into a terminal drawn by a terminal program loses its control characters.
- What a program in a terminal prints is data: it cannot call the host, and how often it can cause work in the app is limited.
- Commands and shells are looked up on `PATH`, not in the folder the app was started in.
- State that does not satisfy the app's proved invariants is set aside, not used.

[docs/desktop.md](docs/desktop.md) has the details.

## What it does not

- An app runs with the rights of its user. Its commands and terminals can do whatever the user can, so install only apps you trust. The host is no sandbox for an app.
- A page trusts the scripts and widgets its app ships with it.
- The web view (WebView2, WebKit, WebKitGTK) is the system's: keep the system up to date.
- Compiled app packages carry no signature of ours. Check where a package comes from.

A report about an app that harms the user it was written to serve is about that app. A report about a web page, a file, a program's output or another local user that gets more than this page says is about the host, and very welcome.
