(* The desktop host's regression checks: ol_desktop.ml built against
   fake_host.c (no window; a script plays the pages' part), run on the app
   app.ol, a start to a check; and, with --terminals, on term.ol, whose
   terminals std/term.ol draws. Each check says what a user's program met
   before the fix.

   usage: checks [--terminals] OL_DESKTOP.exe APP.olapp
          checks --child WHAT ...   what the checks run in a terminal *)

(* ---------- the programs run in a terminal ---------- *)

let raw_terminal () =
  if Sys.unix then begin
    let t = Unix.tcgetattr Unix.stdin in
    Unix.tcsetattr Unix.stdin Unix.TCSANOW
      { t with Unix.c_icanon = false; c_echo = false; c_isig = false; c_icrnl = false; c_opost = false; c_vmin = 1; c_vtime = 0 }
  end

(* what comes to read within so many seconds *)
let read_for seconds =
  let b = Buffer.create 256 and chunk = Bytes.create 65536 in
  let until = Unix.gettimeofday () +. seconds in
  let rec go () =
    let left = until -. Unix.gettimeofday () in
    if left > 0. then
      match Unix.select [ Unix.stdin ] [] [] left with
      | [ _ ], _, _ ->
          let n = Unix.read Unix.stdin chunk 0 65536 in
          if n > 0 then (Buffer.add_subbytes b chunk 0 n; go ())
      | _ -> go ()
      | exception Unix.Unix_error (Unix.EINTR, _, _) -> go ()
  in
  (try go () with Unix.Unix_error _ -> ());
  Buffer.contents b

let () =
  match Array.to_list Sys.argv with
  | _ :: "--child" :: what ->
      set_binary_mode_out stdout true;
      let save f s = let oc = open_out_bin f in output_string oc s; close_out oc in
      (match what with
       | [ "paste"; file ] ->
           (* asks for pastes in brackets, and keeps what it is sent *)
           raw_terminal ();
           print_string "\027[?2004h"; flush stdout;
           save file (read_for 2.)
       | [ "queries"; n; seconds ] ->
           (* asks where the cursor is, again and again, and reads no answer *)
           raw_terminal ();
           for _ = 1 to int_of_string n do print_string "\027[6n" done;
           flush stdout;
           Unix.sleepf (float_of_string seconds)
       | [ "lines"; n; code ] ->
           for i = 1 to int_of_string n do Printf.printf "%07d the quick brown fox jumps over the lazy dog\r\n" i done;
           flush stdout;
           exit (int_of_string code)
       | [ "notes"; n ] ->
           for i = 1 to int_of_string n do Printf.printf "\027]9;note %d\007\027]9;4;1;%d\007" i (i mod 100) done;
           flush stdout
       | [ "stubborn"; file ] ->
           (* does not end when it is asked to *)
           if Sys.unix then Sys.set_signal Sys.sighup Sys.Signal_ignore;
           save file (string_of_int (Unix.getpid ()));
           Unix.sleepf 60.
       | _ -> exit 2);
      exit 0
  | _ -> ()

(* ---------- the checks ---------- *)

let terminals = Sys.argv.(1) = "--terminals"
let exe = Sys.argv.(if terminals then 2 else 1)
let app = Sys.argv.(if terminals then 3 else 2)
let failures = ref 0

let check name ok =
  if not ok then begin
    incr failures;
    Printf.printf "FAILED: %s\n%!" name
  end

let read_file f =
  try
    let ic = open_in_bin f in
    let s = really_input_string ic (in_channel_length ic) in
    close_in ic;
    s
  with Sys_error _ -> ""

let write_file f s =
  let oc = open_out_bin f in
  output_string oc s;
  close_out oc

let has s sub =
  let n = String.length sub in
  let rec go i = i + n <= String.length s && (String.sub s i n = sub || go (i + 1)) in
  go 0

let root =
  let d = Filename.concat (Filename.get_temp_dir_name ()) (Printf.sprintf "ol-desk-audit-%d" (Unix.getpid ())) in
  Sys.mkdir d 0o755;
  d

let count = ref 0

(* a data directory of its own *)
let data () =
  incr count;
  let d = Filename.concat root (string_of_int !count) in
  Sys.mkdir d 0o755;
  d

let json_str s =
  let b = Buffer.create (String.length s + 2) in
  Buffer.add_char b '"';
  String.iter (function '"' -> Buffer.add_string b "\\\"" | '\\' -> Buffer.add_string b "\\\\" | c -> Buffer.add_char b c) s;
  Buffer.add_char b '"';
  Buffer.contents b

(* a page's event, as the page sends it: one row of one input *)
let event input row = Printf.sprintf "call 0 __ol_tick [{%s:[[%s]]}]" (json_str input) (String.concat "," row)
let widget name value = event "widget" [ json_str "k"; "0"; json_str name; value ]
let first = "call 0 __ol_tick [{}]"

type ran = { out : string; log : string; data : string }

(* the host on the script (the page's first tick, then the lines), in a data
   directory: what it printed, and what it asked of its windows *)
let run ?(args = []) ?data:(d = data ()) script =
  let log = Filename.concat d "fake.log" and sc = Filename.concat d "script" and out = Filename.concat d "out.txt" in
  write_file sc (String.concat "\n" script ^ "\n");
  Unix.putenv "OL_FAKE_LOG" log;
  Unix.putenv "OL_FAKE_SCRIPT" sc;
  Unix.putenv "OL_DESKTOP_BACKGROUND" "1";
  let code =
    let o = Unix.openfile out [ Unix.O_WRONLY; Unix.O_CREAT; Unix.O_TRUNC ] 0o644 in
    let pid = Unix.create_process exe (Array.of_list ([ exe; app; "--data"; d ] @ args)) Unix.stdin o o in
    Unix.close o;
    (* (a host that hangs is ended, and has failed) *)
    let rec ended n =
      match Unix.waitpid [ Unix.WNOHANG ] pid with
      | 0, _ when n = 0 ->
          (try Unix.kill pid Sys.sigkill with Unix.Unix_error _ -> ());
          ignore (Unix.waitpid [] pid);
          check "the host does not hang" false;
          0
      | 0, _ -> Unix.sleepf 0.02; ended (n - 1)
      | _, Unix.WEXITED c -> c
      | _, (Unix.WSIGNALED s | Unix.WSTOPPED s) -> 1000 + abs s
    in
    ended 3000
  in
  let r = { out = read_file out; log = read_file log; data = d } in
  check (Printf.sprintf "the host ends well (it ended with %d, having said: %s)" code r.out) (code = 0);
  check ("no call or wake raised: " ^ r.log) (not (has r.log "\nraised "));
  check ("no tick or call failed: " ^ r.out) (not (has r.out " failed: "));
  r

(* the saved facts of a state relation, as --load-only --show prints them *)
let show (r : ran) rel = (run ~data:r.data ~args:[ "--load-only"; "--show"; rel ] []).out

let big = "9007199254740993" (* 2^53 + 1 *)

let lines_of s = String.split_on_char '\n' s
let log_lines (r : ran) starts = List.filter (fun l -> String.length l >= String.length starts && String.sub l 0 (String.length starts) = starts) (lines_of r.log)
let rec remove_tree f =
  match Unix.lstat f with
  | { Unix.st_kind = Unix.S_DIR; _ } ->
    Array.iter (fun g -> remove_tree (Filename.concat f g)) (Sys.readdir f);
    (try Unix.rmdir f with Unix.Unix_error _ -> ())
  | _ -> (try Unix.unlink f with Unix.Unix_error _ -> ())
  | exception Unix.Unix_error _ -> ()

let ends () =
  if !failures > 0 then begin
    Printf.printf "desktop host: %d checks failed (what the runs left is in %s)\n" !failures root;
    exit 1
  end;
  remove_tree root

let page_checks () =
  (* An int beyond 2^53 reaches the page as a BigInt, not as a number rounded
     to another int; and the page's answer (its digits) is that int. Before:
     the page was sent the number 9007199254740993, which JavaScript reads
     as ...992, and a click on the element named the wrong key. *)
  let r = run [ first; event "click" [ json_str "btn"; json_str big ] ] in
  check ("a key beyond 2^53 goes to the page as a BigInt: " ^ r.log) (has r.log ("[\"btn\"," ^ big ^ "n,"));
  let s = show r "last" in
  check ("the page's click on it comes back as that key: " ^ s) (has s ("btn (z " ^ big ^ ")"));
  (* --render-json stays JSON *)
  let f = Filename.concat r.data "page.json" in
  ignore (run ~data:r.data ~args:[ "--render-json"; f ] []);
  check "--render-json writes the key as JSON" (has (read_file f) ("[\"btn\"," ^ big ^ ","));
  (* A string with half a surrogate pair (JSON.stringify writes it \ud83d) is
     text all the same: U+FFFD in its place. Before: bytes that are not
     UTF-8 went to the program. *)
  let r = run [ first; widget "say" "\"a\\ud83dz\"" ] in
  let s = show r "said" in
  check ("a lone surrogate from the page is U+FFFD: " ^ String.escaped s) (has s "a\xef\xbf\xbdz (z 5)");
  let r = run [ first; widget "say" "\"\\ude00\\ud83d\\ude00\\ud83d\\u0041\"" ] in
  let s = show r "said" in
  check
    ("a pair is its character, the halves around it U+FFFD: " ^ String.escaped s)
    (has s "\xef\xbf\xbd\xf0\x9f\x98\x80\xef\xbf\xbdA (z 11)");
  (* a malformed \u escape is a malformed call (said so), not an exception *)
  let r = run [ first; widget "say" "\"\\uzzzz\"" ] in
  check ("a bad \\u escape is refused as malformed: " ^ r.out) (has r.out "a malformed call from the page");
  (* a number where the program wants text: all its digits (before: 1.23457e+06) *)
  let r = run [ first; widget "say" "1234567" ] in
  let s = show r "said" in
  check ("a number given for text keeps its digits: " ^ s) (has s "1234567 (z 7)");
  let r = run [ first; widget "say" "0.1" ] in
  let s = show r "said" in
  check ("so does one that is no integer: " ^ s) (has s "0.1 (z 3)");
  (* Files. One over 4 MB is refused by its size, before it is read (before:
     all of it was read first, whatever its size). *)
  let d = data () in
  let small = Filename.concat d "small.txt" and large = Filename.concat d "large.bin" and bad = Filename.concat d "latin1.txt" in
  write_file small "hello";
  write_file bad "caf\xe9";
  write_file large (String.make ((4 * 1024 * 1024) + 1) 'x');
  let code_of r rel = show r rel in
  let r = run [ first; widget "read" (json_str small) ] in
  check ("read_file gives a file's text: " ^ code_of r "got") (has (code_of r "got") "(z 0) (z 5)");
  let r = run [ first; widget "read" (json_str large) ] in
  check ("read_file: over 4 MB is code 2: " ^ code_of r "got") (has (code_of r "got") "(z 2) (z 0)");
  let r = run [ first; widget "read" (json_str bad) ] in
  check ("read_file: not UTF-8 is code 3: " ^ code_of r "got") (has (code_of r "got") "(z 3) (z 0)");
  let r = run [ first; widget "read" (json_str (Filename.concat d "none")) ] in
  check ("read_file: no file is code 1: " ^ code_of r "got") (has (code_of r "got") "(z 1) (z 0)");
  let r = run [ first; widget "readtext" (json_str large) ] in
  check ("read_text: over 4 MB is code 2: " ^ code_of r "got_text") (has (code_of r "got_text") "(z 2)");
  if Sys.unix then begin
    (* 1 TB, none of it on disk: read whole, it would not fit in memory *)
    let huge = Filename.concat d "huge.bin" in
    let fd = Unix.openfile huge [ Unix.O_WRONLY; Unix.O_CREAT ] 0o644 in
    let sparse = try Unix.LargeFile.ftruncate fd 1_099_511_627_776L; true with Unix.Unix_error _ -> false in
    Unix.close fd;
    if sparse then begin
      let r = run [ first; widget "read" (json_str huge); widget "readtext" (json_str huge) ] in
      check ("read_file: a file too big to hold is code 2: " ^ code_of r "got") (has (code_of r "got") "(z 2) (z 0)");
      check ("read_text: a file too big to hold is code 2: " ^ code_of r "got_text") (has (code_of r "got_text") "(z 2)")
    end;
    Sys.remove huge
  end;
  (* A saved state the host cannot read is set aside, like one that breaks a
     property (before: left in place, and written over at the next save). *)
  let d = data () in
  let st = Filename.concat d "state.olstate" in
  write_file st "(ol-state-9 (a later version's))";
  let r = run ~data:d ~args:[ "--load-only" ] [] in
  check ("an unreadable saved state is said to be set aside: " ^ r.out) (has r.out "set aside");
  let kept = List.filter (fun f -> has f "state.olstate.") (Array.to_list (Sys.readdir d)) in
  check
    ("an unreadable saved state is kept beside it: " ^ String.concat " " kept)
    (List.exists (fun f -> read_file (Filename.concat d f) = "(ol-state-9 (a later version's))") kept);
  check "and is no longer the saved state" (not (Sys.file_exists st));
  (* What a terminal printed, kept from an earlier run for a tab the app no
     longer has, is not kept for ever (before: loaded and written again at
     every save, a note and 120 lines longer each start). *)
  let d = data () in
  let sb = Filename.concat d "scrollback" in
  Sys.mkdir sb 0o755;
  write_file (Filename.concat sb "99.log") "what a tab that is gone printed\r\n";
  let r = run ~data:d [ first ] in
  check
    ("the scrollback of a tab that is gone is not saved again: " ^ String.concat " " (Array.to_list (Sys.readdir sb)))
    (Array.for_all (fun f -> not (has f "99")) (Sys.readdir sb));
  (* the command line's token is its user's alone *)
  if Sys.unix then begin
    let st = Unix.stat (Filename.concat r.data "cli.json") in
    check (Printf.sprintf "cli.json (the command line's token) is readable by its user only: %o" st.Unix.st_perm)
      (st.Unix.st_perm land 0o077 = 0)
  end;
  (* A process whose pty fact goes: the pages forget what it printed, as the
     host does (before: each page kept up to 2 MB of every process there had
     ever been, and showed it to a later one of the same id). *)
  (* (the state a tick makes is what the next tick's pty facts are derived from) *)
  let nop = widget "nop" (json_str "") in
  (* (a page gets what a process prints once it has asked for it) *)
  let r = run [ first; "call 0 __ol_pty_attach [1]"; widget "run" (json_str "echo hi"); nop; "wait 300"; widget "run" (json_str ""); nop ] in
  check ("what the process printed went to the page: " ^ r.log) (has r.log "eval 0 olhost._data(1,");
  check ("the pages are told to forget a process that is gone: " ^ r.log) (has r.log "eval 0 olhost._forget(1)");
  (* A page loaded again (F5 in the web view) says its first tick is one:
     it is sent its page anew (before: nothing, the page being what the host
     had sent the one before, so the window stayed blank). *)
  let count_results (r : ran) = List.length (List.filter (fun l -> has l "olhost._result(") (String.split_on_char '\n' r.log)) in
  let r = run [ "call 0 __ol_tick [{},true]"; first; "call 0 __ol_tick [{},false]" ] in
  check ("a page that has its page is not sent it again: " ^ r.log) (count_results r = 1);
  let r = run [ "call 0 __ol_tick [{},true]"; "call 0 __ol_tick [{},true]" ] in
  check ("a page loaded again is sent its page again: " ^ r.log) (count_results r = 2);
  (* The host takes a call only with its window's key, which the app's page
     has and no other document in the window, or frame in the page, does.
     Before: any document the window came to show could run the app's
     programs, and type in its terminals. *)
  let raw line = "raw" ^ line in
  let bad = "call 0 __ol_tick [\"00000000000000000000000000000000\",{\"widget\":[[\"k\",0,\"say\",\"wrong key\"]]}]" in
  let r = run [ first; widget "say" (json_str "the app"); raw (widget "say" (json_str "no key")); raw bad ] in
  let s = show r "said" in
  check ("a call without the window's key does nothing: " ^ s) (has s "the app");
  check ("and is said to be refused: " ^ r.out) (has r.out "a call that is not the app's page's was refused");
  check "and is not answered" (List.length (log_lines r "return") = 2);
  let r2 = run [ first ] in
  let key (r : ran) = match log_lines r "html 0 " with [ l ] -> String.sub l 7 (String.length l - 7) | _ -> "" in
  check
    (Printf.sprintf "a window's key is 128 random bits, new at each start: %s %s" (key r) (key r2))
    (String.length (key r) = 32 && String.length (key r2) = 32 && key r <> key r2);
  ends ();
  print_endline
    "desktop host: calls by the window's key only, ints beyond 2^53 to and from a page, lone surrogates, files by size, an unreadable state set aside, old scrollback, the token's mode, forgotten processes, a page loaded again"

(* ---------- terminals drawn by std/term.ol ---------- *)

let child words =
  let q s = if has s " " then "\"" ^ s ^ "\"" else s in
  let me = if Filename.is_relative Sys.executable_name then Filename.concat (Sys.getcwd ()) Sys.executable_name else Sys.executable_name in
  String.concat " " (List.map q (me :: "--child" :: words))

let size = "call 0 __ol_term [1,\"size\",100,24]"
let shown = "call 0 __ol_term [0,\"shown\",[1],true]"
let nop = widget "nop" (json_str "")
let start words = [ first; widget "run" (json_str (child words)); nop; size; shown ]
let timed f = let t = Unix.gettimeofday () in let r = f () in (r, Unix.gettimeofday () -. t)

let terminal_checks () =
  (* Pasted text is text: the end of the paste cannot be in it. Before: what
     was copied (from a web page, say) could end the paste itself, and the
     rest of it was typed, as commands. *)
  if Sys.unix then begin
    let got = Filename.concat root "pasted" in
    let paste = "call 0 __ol_term [1,\"paste\",\"one\\u001b[201~\\rtwo\\u0003\\u009b201~three\\ttab\\nline\"]" in
    ignore (run (start [ "paste"; got ] @ [ "wait 700"; paste; "wait 1800" ]));
    let g = read_file got in
    check ("a paste ends where the host ends it: " ^ String.escaped g)
      (g = "\027[200~one[201~\rtwo201~three\ttab\rline\027[201~" || g = "\027[200~one[201~\rtwo201~three\ttab\nline\027[201~")
  end;
  (* A program that asks and does not read the answers: the host goes on.
     Before: it waited, windows and all, for the program to read. *)
  let r, t = timed (fun () -> run (start [ "queries"; "4000"; "8" ] @ [ "wait 2500"; widget "text" (json_str "still here"); "wait 100" ])) in
  check ("the host answers its page meanwhile: " ^ show r "doc") (has (show r "doc") "still here");
  check (Printf.sprintf "and does not wait for a program that does not read: %.1f s" t) (t < 7.);
  (* A long output comes whole, its end before the news that the process
     ended, and in pieces: the page's calls are answered in between. Before:
     all that waited was one tick of the terminal, which froze the windows
     for as long as it took, and past some length ran out of fuel, and the
     output was lost. *)
  let r = run (start [ "lines"; "12000"; "3" ] @ [ "until 40000 0012000 the quick"; "wait 300" ]) in
  let last = match List.rev (log_lines r "eval 0 olhost._term(1,") with l :: _ -> l | [] -> "" in
  check "a long output is drawn to its end" (has last "0012000 the quick brown fox");
  check ("nothing of it is out of fuel: " ^ r.out) (not (has r.out "fuel bound"));
  check ("the app hears of its end: " ^ show r "ended") (has (show r "ended") "(z 3)");
  let frames = List.length (log_lines r "eval 0 olhost._term(1,") in
  check (Printf.sprintf "it is drawn as it comes: %d drawings" frames) (frames > 5);
  (* What a program asks of the app is a tick each: at most so many. Before:
     five thousand notifications were five thousand ticks. *)
  let r = run (start [ "notes"; "3000" ] @ [ "wait 4000"; nop ]) in
  let count rel = match String.split_on_char '(' (show r rel) with _ :: _ :: n :: _ -> n | _ -> "" in
  let number s = Scanf.sscanf (String.concat "" (String.split_on_char 'z' s)) " %d" Fun.id in
  let n = try number (count "notes") with _ -> -1 and p = try number (count "steps") with _ -> -1 in
  check (Printf.sprintf "notifications have an allowance: %d of 3000 (%s)" n (show r "notes")) (n > 0 && n <= 100);
  check (Printf.sprintf "progress too: %d of 3000" p) (p > 0 && p <= 100);
  check ("the latest of them is not lost: " ^ show r "notes") (has (show r "notes") "note 3000");
  (* A file the app writes for the user keeps its mode, and a link its file *)
  if Sys.unix then begin
    let d = data () in
    let real = Filename.concat d "real.sh" and link = Filename.concat d "link.sh" and fresh = Filename.concat d "new.txt" in
    write_file real "old";
    Unix.chmod real 0o754;
    Unix.symlink real link;
    ignore (run [ first; widget "text" (json_str "new text"); widget "write" (json_str link); widget "write" (json_str fresh) ]);
    check "write_text writes the file a link leads to" (read_file real = "new text" && (Unix.lstat link).Unix.st_kind = Unix.S_LNK);
    check (Printf.sprintf "and leaves its mode: %o" (Unix.stat real).Unix.st_perm) ((Unix.stat real).Unix.st_perm = 0o754);
    let mask = Unix.umask 0 in
    ignore (Unix.umask mask);
    check (Printf.sprintf "a new file has a program's usual mode: %o" (Unix.stat fresh).Unix.st_perm)
      ((Unix.stat fresh).Unix.st_perm = 0o666 land lnot mask)
  end;
  (* A process that will not end is ended with the app. Before: it stayed. *)
  if Sys.unix then begin
    let pid = Filename.concat root "stubborn" in
    let _, t = timed (fun () -> run (start [ "stubborn"; pid ] @ [ "wait 700" ])) in
    let p = try int_of_string (read_file pid) with Failure _ -> -1 in
    Unix.sleepf 0.2;
    let alive = p > 0 && (try Unix.kill p 0; true with Unix.Unix_error _ -> false) in
    if alive then (try Unix.kill p Sys.sigkill with Unix.Unix_error _ -> ());
    check (Printf.sprintf "no process outlives the app (%d), nor holds it up: %.1f s" p t) (p > 0 && (not alive) && t < 6.)
  end;
  ends ();
  print_endline
    "desktop host, terminals: a paste stays one, programs that do not read, long outputs in pieces, requests by allowance, files written for the user, no process left"

let () = if terminals then terminal_checks () else page_checks ()
