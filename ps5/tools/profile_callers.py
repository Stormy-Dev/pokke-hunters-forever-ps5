#!/usr/bin/env python3
"""profile_callers.py <ps5/logs/profile-….txt> [top] [helpers]: the busiest drawing threads' samples by the function that really ran (what was inlined counted
in), with the inlined parts that cost the most in each. The ELF must be the build that ran (ps5/game/build/llvm-pie.elf)."""
import sys, subprocess, collections, os
os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
L = open(sys.argv[1]).read().split("\n"); top = int(sys.argv[2]) if len(sys.argv) > 2 else 30; E = "/work/ps5/game/build/llvm-pie.elf"
def box(c, i=""): return subprocess.run(["docker", "run", "--rm", "-i", "--platform", "linux/amd64", "-v", os.getcwd() + ":/work", "mhforever-ps5-build:3", "bash", "-c", c], input=i, capture_output=True, text=True).stdout
base = int(L[0].split()[1], 16) - int(box(f"llvm-nm {E} | grep ' mhf_profile_anchor$'").split()[0], 16)
S = [tuple(int(x, 16) for x in l.split()[:2]) for l in L[1:] if l.strip() and not l.startswith("sym ")]
A = sorted({a for a, _ in S if 0 < a - base < 0x4000000})
B = box(f"llvm-symbolizer --obj={E} --functions=short --inlines", "\n".join(hex(a - base) for a in A)).strip().split("\n\n")
F = {a: [(x[i], x[i + 1].split("/")[-1].rsplit(":", 1)[0]) for i in range(0, len(x) - 1, 2)] for a, b in zip(A, B) for x in [b.split("\n")]}
helpers = "helpers" in sys.argv  # the threads that share out the in-between pictures, not the drawing threads
out, inner, n, threads = collections.Counter(), collections.defaultdict(collections.Counter), 0, set()
for a, t in S:
    f = F.get(a)
    if f and any("ge.cpp" in w for _, w in f): threads.add(t)
if helpers:
    threads = {t for a, t in S if any("interpolation_replay" in w for _, w in F.get(a, []))} - threads
for a, t in S:
    if t not in threads: continue
    n += 1; f = F.get(a) or [("(system)", "")]
    k = f[-1][0] + " " + f[-1][1].split(":")[0]; out[k] += 1
    own = next((x for x in f if x[1].split(":")[0].endswith((".cpp", ".hpp"))), f[0]); inner[k][own[0][:32] + " " + own[1]] += 1
print(n, "samples on", len(threads), "helper threads" if helpers else "drawing threads")
for k, c in out.most_common(top): print("%5.1f %%  %s" % (100 * c / n, k[:70]), "|", "; ".join("%s %.1f" % (x, 100 * y / n) for x, y in inner[k].most_common(12 if helpers else 4)))
