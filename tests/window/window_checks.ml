(* Checks of the host's windows, with the OS's web view: an app's window keeps
   the app's page, whatever a link, a script, a form or a frame of it does,
   and only that page's calls count.

   The host runs on app.ol, whose page plays one step at a time (shell.html):
   which one, it asks the server here, and says to it what came of it. On
   Windows the windows are on a desktop that is never shown; elsewhere they
   are on the screen.

   usage: window_checks OL_DESKTOP.exe APP.olapp [STEP...] *)

let port = 47615 (* shell.html's *)
let whole f = if Filename.is_relative f then Filename.concat (Sys.getcwd ()) f else f
let exe = whole Sys.argv.(1)
let app = whole Sys.argv.(2)
let failures = ref 0
let check name ok =
  if not ok then begin
    incr failures;
    print_endline ("FAILED: " ^ name)
  end
let has s sub = try ignore (Str.search_forward (Str.regexp_string sub) s 0); true with Not_found -> false
let read_file f = try In_channel.with_open_bin f In_channel.input_all with Sys_error _ -> ""

(* ---------- the server: a page elsewhere, and what the pages say ---------- *)

let lock = Mutex.create ()
let step = ref ""
let asked : string list ref = ref [] (* the paths asked for, latest first *)
let locked f = Mutex.protect lock f

(* a page that is not the app's: it says it runs, and tries the host's calls *)
let other name =
  Printf.sprintf
    {|<!doctype html><title>%s</title><script>
const say = (k, v) => fetch("/say?" + k + "=" + v);
say("runs", "%s");
const call = JSON.stringify({ id: "1", method: "__ol_tick", params: [{ widget: [["k", 0, "say", "another page"]] }] });
try { __ol_tick({ widget: [["k", 0, "say", "another page"]] }); } catch (e) { }
try { __ol_tick("", { widget: [["k", 0, "say", "another page"]] }); } catch (e) { }
try { window.chrome.webview.postMessage(call); } catch (e) { }
try { window.webkit.messageHandlers.__webview__.postMessage(call); } catch (e) { }
if (top !== window) try { top.location.href = "/other.html?from-a-frame"; } catch (e) { }
</script>|}
    name name

let page path =
  match path with
  | "/step" -> locked (fun () -> !step)
  | "/frame.html" -> other "frame"
  | "/other.html" -> other "other"
  | "/first.html" -> "<!doctype html><title>first</title><script>setTimeout(() => { location.href = '/second.html'; }, 200)</script>"
  | _ -> "ok"

let serve s =
  let b = Bytes.create 8192 in
  let n = try Unix.read s b 0 8192 with Unix.Unix_error _ -> 0 in
  (match String.split_on_char ' ' (Bytes.sub_string b 0 n) with
   | _ :: path :: _ ->
       if Sys.getenv_opt "CHECKS_TRACE" <> None then prerr_endline (Bytes.sub_string b 0 n);
       locked (fun () -> asked := path :: !asked);
       let bare = List.hd (String.split_on_char '?' path) in
       let body = page bare in
       let kind = if Filename.check_suffix bare ".html" then "text/html" else "text/plain" in
       let r =
         Printf.sprintf "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nAccess-Control-Allow-Origin: *\r\nCache-Control: no-store\r\nContent-Length: %d\r\nConnection: close\r\n\r\n%s"
           kind (String.length body) body
       in
       (try ignore (Unix.write_substring s r 0 (String.length r)) with Unix.Unix_error _ -> ())
   | _ -> ());
  try Unix.close s with Unix.Unix_error _ -> ()

let start_server () =
  let l = Unix.socket Unix.PF_INET Unix.SOCK_STREAM 0 in
  if Sys.unix then Unix.setsockopt l Unix.SO_REUSEADDR true;
  Unix.bind l (Unix.ADDR_INET (Unix.inet_addr_loopback, port));
  Unix.listen l 16;
  let rec go () =
    (match Unix.accept l with
     | s, _ -> ignore (Thread.create serve s)
     | exception Unix.Unix_error (e, _, _) -> prerr_endline ("accept: " ^ Unix.error_message e); Unix.sleepf 0.01);
    go ()
  in
  ignore (Thread.create go ())

(* ---------- the host, a step a run ---------- *)

external launch_hidden : string -> string -> string -> int = "ol_test_launch"

let root = Filename.concat (Filename.get_temp_dir_name ()) (Printf.sprintf "ol-window-checks-%d" (Unix.getpid ()))
let mkdir d = try Unix.mkdir d 0o700 with Unix.Unix_error (Unix.EEXIST, _, _) -> ()

type ran = { out : string; asked : string list }

let host data out =
  let argv = [ exe; app; "--data"; data ] in
  if Sys.win32 then launch_hidden (String.concat " " (List.map (fun a -> "\"" ^ a ^ "\"") argv)) data out
  else
    let o = Unix.openfile out [ Unix.O_WRONLY; Unix.O_CREAT; Unix.O_TRUNC ] 0o600 in
    let pid = Unix.create_process exe (Array.of_list argv) Unix.stdin o o in
    Unix.close o;
    pid

let rec ended pid tries =
  match Unix.waitpid [ Unix.WNOHANG ] pid with
  | 0, _ -> tries > 0 && (Unix.sleepf 0.05; ended pid (tries - 1))
  | _ -> true
let stop pid =
  (try Unix.kill pid Sys.sigkill with Unix.Unix_error _ -> ());
  ignore (try ended pid 100 with Unix.Unix_error _ -> true)

let run name =
  let data = Filename.concat root name in
  mkdir data;
  let out = Filename.concat data "out.txt" in
  if Sys.win32 then Out_channel.with_open_bin (Filename.concat data "WebView2Loader.dll") (fun oc -> output_string oc (read_file "planted.dll"));
  locked (fun () -> step := name; asked := []);
  let pid = host data out in
  let is_end p = has p "/say?end=" in
  let rec wait tries =
    if (not (locked (fun () -> List.exists is_end !asked))) && tries > 0 && not (ended pid 0) then begin
      Unix.sleepf 0.05;
      wait (tries - 1)
    end
  in
  wait 300;
  Unix.sleepf 0.3;
  stop pid;
  check (name ^ ": a library in the folder the host was started in is not loaded") (not (Sys.file_exists (Filename.concat data "loaded.txt")));
  { out = read_file out; asked = locked (fun () -> List.rev !asked) }

(* ---------- the steps ---------- *)

let alive name (r : ran) =
  check (Printf.sprintf "%s: the app's page is still the window's (%s)" name (String.concat " " r.asked)) (List.mem "/say?end=the%20app" r.asked);
  check (Printf.sprintf "%s: no other page told the app anything (%s)" name (String.concat " " r.asked)) (List.mem "/say?told=" r.asked)
(* (WebView2 may ask for the page it is not to load, and drops the answer) *)
let stayed name (r : ran) =
  alive name r;
  check (Printf.sprintf "%s: no other page runs (%s)" name (String.concat " " r.asked)) (not (List.mem "/say?runs=other" r.asked))
let opened (r : ran) = List.filter (fun l -> has l "open_url ") (String.split_on_char '\n' r.out)

let steps =
  [ ("link", fun r ->
        stayed "link" r;
        check ("link: it opens in the browser, once: " ^ r.out) (List.length (opened r) = 1 && has r.out "/other.html"));
    ("move", stayed "move");
    ("form", stayed "form");
    ("popup", stayed "popup");
    ("place", fun r ->
        stayed "place" r;
        check ("place: a link to a place in the page goes there: " ^ String.concat " " r.asked) (List.mem "/say?place=%23there" r.asked));
    ("frame", fun r ->
        stayed "frame" r;
        check ("frame: a frame loads, and says so: " ^ String.concat " " r.asked)
          (List.mem "/say?runs=frame" r.asked && List.mem "/say?loaded=frame" r.asked));
    ("reload", fun r ->
        alive "reload" r;
        check ("reload: the page loads again: " ^ String.concat " " r.asked)
          (List.length (List.filter (( = ) "/step") r.asked) = 2));
    ("browse", fun r ->
        alive "browse" r;
        check ("browse: a browser window goes where it likes: " ^ String.concat " " r.asked) (List.mem "/second.html" r.asked)) ]

let rec remove f =
  try
    if Sys.is_directory f then begin
      Array.iter (fun n -> remove (Filename.concat f n)) (Sys.readdir f);
      Sys.rmdir f
    end
    else Sys.remove f
  with Sys_error _ -> ()

let () =
  mkdir root;
  Unix.putenv "OL_DESKTOP_BACKGROUND" "1";
  Unix.putenv "OL_DESKTOP_WEB_DATA" (Filename.concat root "web");
  if not (Sys.file_exists app) then failwith (app ^ " is not there");
  start_server ();
  let only = List.tl (List.tl (List.tl (Array.to_list Sys.argv))) in
  List.iter (fun (name, f) -> if only = [] || List.mem name only then f (run name)) steps;
  if !failures > 0 then begin
    Printf.printf "windows: %d checks failed (what the runs left is in %s)\n" !failures root;
    exit 1
  end;
  (* (the web view's processes end a moment after the host) *)
  let rec clean tries = remove root; if Sys.file_exists root && tries > 0 then (Unix.sleepf 0.5; clean (tries - 1)) in
  clean 20;
  print_endline "windows: links, scripts, forms, popups, frames and reloads leave the app its window; a browser window goes where it likes"
