#!/usr/bin/env python3
"""Runs the game title on the console without a hand on it, and keeps the run's log.

  ps5/tools/ps5run.py --seconds 120 --input "12:start/0.3,22:cross/1.0,60:sup/6" [--arg --logic-fps --arg 120]

1. Makes sure ps5vkctl (PS5_Vulkan's resident agent, port 9111) runs: if not, uploads build/ps5vkctl/ps5vkctl.elf and
   starts it through the Payload Manager (port 8084), as its web page does.
2. Writes /data/mhforever/log_host.txt (this machine's address, where the title sends its log) and
   /data/mhforever/args.txt for this run (the player's own one is kept and put back afterwards): the player's
   arguments, then --seconds (the game ends itself), --input (scripted buttons and sticks) and any --arg; --env
   KEY=VALUE lines go to /data/mhforever/env.txt for the run (emptied afterwards).
3. Closes the title if it runs, starts it, follows the UDP log (ps5/tools/logrecv.py must be running) until the game
   ends or the time is up, closes the title, and writes the run's lines to ps5/logs/run-<time>.log.
The console's address comes from tools/local.env (PS5_FTP=ftp://<ip>:2121), never from here."""
import argparse, datetime, ftplib, glob, io, os, re, signal, socket, sys, time, urllib.request

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
TITLE = "PPSA20011"  # the game title, whichever release it was built for (build-title.sh MHF_DISC)
ARGS = "/data/mhforever/args.txt"
ENV = "/data/mhforever/env.txt"
LOG_HOST = "/data/mhforever/log_host.txt"
# Runs play from a save of their own, never the player's. --memstick alone does not do it: a console user listed in the
# profiles' players.txt plays from the folder named there, so the runs have a profiles folder of their own too.
PLAYER_STICK = "/data/mhforever/memstick"
TEST_SAVES = ["--memstick", "/data/mhforever/test-stick-p1", "--profiles", "/data/mhforever/test-users"]
AGENT = "/data/pldmgr/payloads/local/ps5vkctl/ps5vkctl.elf"


def console():
    env = open(os.path.join(ROOT, "tools", "local.env")).read()
    m = re.search(r"^PS5_FTP=ftp://([^:/\s]+):?(\d+)?", env, re.M)
    if not m:
        sys.exit("tools/local.env: no PS5_FTP=ftp://<ip>:<port>")
    return m.group(1), int(m.group(2) or 2121)


def own_address(host):
    """This machine's address as the console sees it (the route to the console), for the title's UDP log."""
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.connect((host, 9930))
        return s.getsockname()[0]


def agent(host, command, timeout=15):
    with socket.create_connection((host, 9111), timeout=timeout) as s:
        s.sendall((command + "\n").encode())
        out = b""
        while chunk := s.recv(4096):
            out += chunk
    return out.decode(errors="replace").strip()


def ensure_agent(host, port):
    try:
        if agent(host, "ping", 3).startswith("ok"):
            return
    except OSError:
        pass
    print("[run] starting ps5vkctl", flush=True)
    with ftplib.FTP() as f:
        f.connect(host, port, timeout=20)
        f.login()
        for d in ("/data/pldmgr/payloads/local/ps5vkctl",):
            try:
                f.mkd(d)
            except ftplib.error_perm:
                pass
        with open(os.path.join(ROOT, "build", "ps5vkctl", "ps5vkctl.elf"), "rb") as elf:
            f.storbinary("STOR " + AGENT, elf)
    req = urllib.request.Request(f"http://{host}:8084/loadpayload:{AGENT}", method="POST",
                                 headers={"X-PLDMGR-Request": "1", "Origin": f"http://{host}:8084"})
    urllib.request.urlopen(req, timeout=10).read()
    for _ in range(10):
        time.sleep(1)
        try:
            if agent(host, "ping", 3).startswith("ok"):
                return
        except OSError:
            pass
    sys.exit("[run] ps5vkctl does not answer")


def ftp_read(host, port, path):
    buf = io.BytesIO()
    with ftplib.FTP() as f:
        f.connect(host, port, timeout=20)
        f.login()
        try:
            f.retrbinary("RETR " + path, buf.write)
        except ftplib.error_perm:
            return None
    return buf.getvalue().decode(errors="replace")


def ftp_write(host, port, path, text):
    with ftplib.FTP() as f:
        f.connect(host, port, timeout=20)
        f.login()
        f.storbinary("STOR " + path, io.BytesIO(text.encode()))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seconds", type=int, default=90, help="the game ends itself after this many seconds")
    ap.add_argument("--input", default="", help='scripted input, e.g. "12:start/0.3,22:cross/1.0,60:sup/6"')
    ap.add_argument("--arg", action="append", default=[], help="one more argument line (repeatable)")
    ap.add_argument("--base", default=None, help="arguments instead of the player's args.txt (lines separated by ';')")
    ap.add_argument("--env", action="append", default=[], help="KEY=VALUE for this run (/data/mhforever/env.txt)")
    ap.add_argument("--grace", type=int, default=60, help="seconds past --seconds before the title is closed")
    ap.add_argument("--restore", action="store_true", help="only put the player's args.txt back, empty env.txt, close the title")
    ap.add_argument("--expect", default=None, help="what the log must say once the run does what it is for (a regex); "
                    "not there after --expect-by seconds: the run is ended. Required above 120 s")
    ap.add_argument("--expect-by", type=int, default=75, help="seconds from the launch (at most 90)")
    o = ap.parse_args()
    if o.seconds > 120 and not o.expect and not o.restore:
        sys.exit("[run] refused: a run over 120 s needs --expect '<regex>', the sign that it does what it is for")
    o.expect_by = min(o.expect_by, 90)
    signal.signal(signal.SIGTERM, lambda *_: sys.exit("[run] told to end"))  # by way of `finally`, which puts things back
    host, port = console()
    ensure_agent(host, port)

    # The player's args.txt, kept on the computer too: a run cut short (Ctrl-C, a killed shell) leaves ours on the console,
    # and the next run puts the player's back from here.
    keep = os.path.join(ROOT, "ps5", "logs", "args-player.txt")
    saved = ftp_read(host, port, ARGS)
    if saved is not None and saved.startswith("# written by ps5/tools/ps5run.py"):
        saved = open(keep).read() if os.path.exists(keep) else None
        print("[run] the console still had a cut-short run's args.txt; the player's comes from", os.path.relpath(keep, ROOT))
    elif saved is not None:
        open(keep, "w").write(saved)
    if o.restore:
        ftp_write(host, port, ENV, "")
        if saved is not None:
            ftp_write(host, port, ARGS, saved)
        print("[run]", agent(host, f"kill {TITLE}", 30))
        return
    base = o.base.split(";") if o.base is not None else [l for l in (saved or "").splitlines()
                                                         if l.strip() and not l.startswith("#")]
    # The player's --seconds/--input would fight ours.
    clean, skip = [], False
    for l in base:
        if skip:
            skip = False
            continue
        if l.strip() in ("--seconds", "--input"):
            skip = True
            continue
        clean.append(l)
    lines = ["# written by ps5/tools/ps5run.py for one run; the player's own is put back afterwards"] + clean + \
            ["--seconds", str(o.seconds)] + TEST_SAVES + (["--input", o.input] if o.input else []) + o.arg
    # Whatever is asked for: only test sticks and test profiles are played from.
    asked = list(zip(o.arg, o.arg[1:] + [""])) + [a for a in zip(clean, clean[1:] + [""]) if a[0].startswith("--memstick-p")]
    for name, value in asked:
        if re.match(r"--(memstick|profiles)", name) and ("=" in name or not value.startswith("/data/mhforever/test-")):
            sys.exit(f"[run] refused: {name} has to be a test stick (/data/mhforever/test-...)")
    logs = sorted(glob.glob(os.path.join(ROOT, "ps5", "logs", "diag-*.log")), key=os.path.getmtime)
    if not logs:
        sys.exit("[run] no ps5/logs/diag-*.log: start ps5/tools/logrecv.py 9930 first")
    log = logs[-1]
    start = os.path.getsize(log)
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    out_path = os.path.join(ROOT, "ps5", "logs", f"run-{stamp}.log")
    try:
        ftp_write(host, port, ARGS, "\n".join(lines) + "\n")
        ftp_write(host, port, ENV, "".join(e + "\n" for e in o.env))
        # Kept after the run: a start by hand then logs to this machine too. Only on the console, never in a package.
        ftp_write(host, port, LOG_HOST, own_address(host) + "\n")
        print("[run] args:", " | ".join(lines[1:]), flush=True)
        print("[run]", agent(host, f"kill {TITLE}", 30), flush=True)
        time.sleep(2)
        print("[run]", agent(host, f"launch {TITLE}", 30), flush=True)
        deadline = time.time() + o.seconds + o.grace
        ended, seen, launched = False, o.expect is None, time.time()
        while time.time() < deadline and not ended:
            time.sleep(2)
            with open(log, encoding="utf-8", errors="replace") as f:
                f.seek(start)
                said = f.read()
            ended = "==== game ended" in said
            if re.search(r"joined: .*\u2192 (" + PLAYER_STICK + r"|/data/mhforever/users/\S*)\s*$", said, re.M):
                print("[run] STOPPED: the game plays from the player's own save, not the test stick", flush=True)
                break
            seen = seen or re.search(o.expect, said) is not None
            if not seen and not ended and time.time() - launched > o.expect_by:
                print(f"[run] GAVE UP after {o.expect_by} s: the log never said '{o.expect}'", flush=True)
                break
        time.sleep(3)
        print("[run]", agent(host, f"kill {TITLE}", 30), flush=True)
    finally:
        # env.txt first: cut short in between, the test stick is played without our settings, never the player's save with them.
        ftp_write(host, port, ENV, "")
        if saved is not None:
            ftp_write(host, port, ARGS, saved)
    with open(log, encoding="utf-8", errors="replace") as f:
        f.seek(start)
        text = f.read()
    with open(out_path, "w", encoding="utf-8") as out:
        out.write(text)
    print(f"[run] {'ended' if ended else 'time up'}; {text.count(chr(10))} log lines in {os.path.relpath(out_path, ROOT)}")


if __name__ == "__main__":
    main()
