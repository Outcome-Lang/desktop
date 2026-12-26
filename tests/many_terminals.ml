(* 4200 terminals, sixteen at a time (dune's comment says why). Before, the
   host could start no more after 4095, however many had ended. *)
open Ol_shim.Shim

let () =
  let n = 4200 in
  let live = ref 0 and started = ref 0 and ended = ref 0 in
  let until = Unix.gettimeofday () +. 120. in
  while !ended < n do
    if Unix.gettimeofday () > until then (Printf.printf "FAILED: %d of %d terminals ended in time\n" !ended n; exit 1);
    while !live < 16 && !started < n do
      (match pty_spawn "true" "" [] 80 24 with
       | _ -> ()
       | exception Failure e -> Printf.printf "FAILED: terminal %d: %s\n" (!started + 1) e; exit 1);
      incr started;
      incr live
    done;
    List.iter
      (fun (k, h, code, _) ->
        if k = ev_exit then begin
          if code <> 0 then (Printf.printf "FAILED: a terminal ended with %d\n" code; exit 1);
          pty_free h;
          decr live;
          incr ended
        end)
      (pty_poll ());
    Unix.sleepf 0.0005
  done;
  Printf.printf "%d terminals, one after another\n" n
