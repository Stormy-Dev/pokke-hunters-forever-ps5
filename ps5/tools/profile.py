#!/usr/bin/env python3
"""Reads the console's sampling profile (MHF_PROFILE=1, ps5/game/profiler.cpp) and names where the time went.

  ps5/tools/profile.py [elf] [--top 40] [--inlines]

Fetches /data/mhforever/profile.txt over FTP (tools/local.env), places the addresses in the title's ELF through the
anchor (default ps5/game/build/llvm-pie.elf, the build that ran), symbolizes them in the build container and prints the
functions with the most samples, per thread. Keeps the raw file in ps5/logs/."""
import collections, datetime, ftplib, io, os, re, subprocess, sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
args = sys.argv[1:]
top = 40
if "--top" in args:
    i = args.index("--top"); top = int(args[i + 1]); del args[i:i + 2]
inlines = "--inlines" in args
if inlines:
    args.remove("--inlines")
elf = os.path.abspath(args[0]) if args else os.path.join(ROOT, "ps5", "game", "build", "llvm-pie.elf")

env = open(os.path.join(ROOT, "tools", "local.env")).read()
m = re.search(r"^PS5_FTP=ftp://([^:/\s]+):?(\d+)?", env, re.M)
buf = io.BytesIO()
with ftplib.FTP() as f:
    f.connect(m.group(1), int(m.group(2) or 2121), timeout=30)
    f.login()
    f.retrbinary("RETR /data/mhforever/profile.txt", buf.write)
text = buf.getvalue().decode()
import glob
for old in glob.glob(os.path.join(ROOT, "ps5", "logs", "profile-*.txt")):
    if open(old).read() == text: # the last run wrote none: without MHF_PROFILE_FROM and MHF_PROFILE_FOR, say
        sys.exit(f"the console still has an old profile ({os.path.basename(old)}): the last run wrote no new one")
raw = os.path.join(ROOT, "ps5", "logs", datetime.datetime.now().strftime("profile-%Y%m%d-%H%M%S.txt"))
open(raw, "w").write(text)
lines = text.split("\n")
anchor = int(lines[0].split()[1], 16)
syms = sorted((int(l.split()[1], 16), l.split()[2]) for l in lines[1:] if l.startswith("sym "))
rows = [[int(x, 16) for x in l.split()] for l in lines[1:] if l.strip() and not l.startswith("sym ")]
samples = [(r[0], r[1]) for r in rows]
tops = {i: r[2] for i, r in enumerate(rows) if len(r) > 2}

rel = os.path.relpath(elf, ROOT)
def container(cmd, stdin=""):
    return subprocess.run(["docker", "run", "--rm", "-i", "--platform", "linux/amd64", "-v", f"{ROOT}:/work",
                           "mhforever-ps5-build:3", "bash", "-c", cmd], input=stdin, capture_output=True, text=True).stdout
nm = container(f"llvm-nm /work/{rel} | grep ' mhf_profile_anchor$'")
base = anchor - int(nm.split()[0], 16)
addrs = sorted({rip for rip, _ in samples} | set(tops.values()))
# Only the title's own addresses: the symbolizer gives no answer for one outside the file, and the answers would shift.
inside = [a for a in addrs if 0 <= a - base < os.path.getsize(elf)]
query = "\n".join(hex(a - base) for a in inside)
out = container(f"llvm-symbolizer --obj=/work/{rel} --functions=short {'--inlines' if inlines else '--no-inlines'}", query)
names = {a: "??  ()" for a in addrs}
for a, block in zip(inside, out.strip().split("\n\n")):
    parts = block.split("\n")
    fn = parts[0] if parts else "??"
    where = parts[1].split("/")[-1] if len(parts) > 1 else ""
    names[a] = fn if inlines else f"{fn}  ({where.split(':')[0]})"

# The symbolizer has no line tables for some of the title (??): its symbol table has the name.
import bisect
table = sorted((int(p[0], 16), p[2]) for p in (l.split() for l in container(f"llvm-nm -n -C /work/{rel}").splitlines())
               if len(p) >= 3 and p[1] in "tTwW")
table_at = [a for a, _ in table]
for a in addrs:
    if names[a].startswith("??"):
        i = bisect.bisect_right(table_at, a - base) - 1
        if i >= 0 and i + 1 < len(table) and a - base < table[i + 1][0]:
            names[a] = f"{table[i][1]}  (symbol table)"

# Outside the title: the nearest system function at or below, if close (libkernel's system calls are short stubs).
starts = [a for a, _ in syms]
for a in addrs:
    if not names[a].startswith("??"):
        continue
    i = bisect.bisect_right(starts, a) - 1
    if i >= 0 and a - starts[i] < 0x400:
        names[a] = f"[{syms[i][1]}+{a - starts[i]:x}]"
    else:
        names[a] = f"?? {a >> 24:x}xxxxxx" + (f" (after {syms[i][1]}+{a - starts[i]:x})" if i >= 0 and a - starts[i] < 0x100000 else "")

by_thread = collections.defaultdict(collections.Counter)
callers = collections.defaultdict(collections.Counter)  # system function -> where it returns to (the top of the stack)
for i, (rip, thread) in enumerate(samples):
    name = names.get(rip, "??")
    by_thread[thread][name] += 1
    if name.startswith("[") and i in tops and not names.get(tops[i], "??").startswith(("??", "[")):
        callers[name.split("+")[0] + "]"][names[tops[i]]] += 1
total = len(samples)
print(f"{total} samples ({raw})")
for thread, counter in sorted(by_thread.items(), key=lambda kv: -sum(kv[1].values())):
    n = sum(counter.values())
    if n < total * 0.02:
        continue
    print(f"\n== thread {thread:x}: {n} samples ({100.0 * n / total:.0f} %)")
    for fn, c in counter.most_common(top):
        print(f"{100.0 * c / n:6.1f} %  {fn[:150]}")

if callers:
    print("\n== system functions by caller (all threads)")
    for fn, counter in sorted(callers.items(), key=lambda kv: -sum(kv[1].values()))[:6]:
        print(f"{fn}: " + ", ".join(f"{c} {name[:70]}" for name, c in counter.most_common(5)))
