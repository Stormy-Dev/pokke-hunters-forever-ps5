#!/usr/bin/env python3
"""Runs the diagnosis title (PPSA20010, `toolchain/b.sh title diag`, ps5/tools/deploy.sh ps5/diag) once and prints its
results. At most 90 s; the title is closed afterwards. Its log is read from the console's own file over FTP, so no
address of this machine goes into the title. Writes ps5/logs/diagrun-*.log.
"""
import datetime, os, re, sys, time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ps5run

TITLE, DONE, SECONDS = "PPSA20010", "==== diag T1 done", 90


def main():
    env = open(os.path.join(ps5run.ROOT, "ps5", "diag", "title.env")).read()
    remote = "/data/mhforever/" + re.search(r'^LOG_NAME="?([^"\n]+)', env, re.M).group(1)
    host, port = ps5run.console()
    ps5run.ensure_agent(host, port)
    ps5run.ftp_write(host, port, remote, "")  # an earlier run's result must not count
    print("[diag]", ps5run.agent(host, f"kill {ps5run.TITLE}", 30), "|", ps5run.agent(host, f"launch {TITLE}", 30), flush=True)
    text, end = "", time.time() + SECONDS
    try:
        while time.time() < end and DONE not in text:
            time.sleep(3)
            text = ps5run.ftp_read(host, port, remote) or ""
    finally:
        ps5run.agent(host, f"kill {TITLE}", 30)
    out = os.path.join(ps5run.ROOT, "ps5", "logs", datetime.datetime.now().strftime("diagrun-%Y%m%d-%H%M%S.log"))
    with open(out, "w", encoding="utf-8") as f:
        f.write(text)
    print("\n".join(l for l in text.splitlines() if re.search(r"PASS|FAIL|check failed|exception|, build ", l) or DONE in l))
    print("[diag]", "finished" if DONE in text else f"NOT finished within {SECONDS} s", "|", os.path.relpath(out, ps5run.ROOT))
    sys.exit(0 if DONE + ": 0 failure" in text else 1)


if __name__ == "__main__":
    main()
