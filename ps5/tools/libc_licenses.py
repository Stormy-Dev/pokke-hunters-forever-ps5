#!/usr/bin/env python3
"""libc_licenses.py <folder of libc objects> <libc sources>: the licence notices of the libc parts linked into a title.

The payload SDK's libc is put together from several projects (FreeBSD, OpenBSD, musl, the SDK's own GPL files); BSD and
MIT parts ask that their notice travels with the binary. Printed: for every object its source's opening comments, equal
notices once, with the files they stand for. An object without a source or a notice ends the build."""
import os
import re
import sys

objects, sources = sys.argv[1], sys.argv[2]


def notice(path):
    """The comments before the first line of code that carry a copyright or a licence."""
    text = open(path, encoding="utf-8", errors="replace").read()
    code = re.search(r"^\s*(#\s*(include|define|if)|(static|extern|int|void|char|typedef)\b)", text, re.M)
    head = text[: code.start()] if code else text
    blocks = re.findall(r"/\*.*?\*/", head, re.S) + ["\n".join(re.findall(r"^//.*$", head, re.M))]
    kept = [b.strip() for b in blocks if re.search(r"copyright|license|public domain", b, re.I)]
    return "\n\n".join(re.sub(r"^\s*(/\*+-?|\*+/|\*|//)[ \t]?", "", b, flags=re.M).replace("*/", "").strip() for b in kept)


# Files taken over without their project's notice: the file of the same project whose notice covers them.
SAME_AS = {"fnmatch.c": "execlp.c"}  # musl (Rich Felker, as its comment says)

found, missing = {}, []
for name in sorted(os.listdir(objects)):
    stem, ext = os.path.splitext(name)
    if ext != ".o":
        continue
    source = next((s for s in (stem + ".c", stem + ".S", stem + ".cpp") if os.path.isfile(os.path.join(sources, s))), None)
    text = notice(os.path.join(sources, SAME_AS.get(source, source))) if source else ""
    if text:
        found.setdefault(text, []).append(source)
    else:
        missing.append(name)
if missing or not found:
    sys.exit("libc_licenses.py: no licence notice for " + (" ".join(missing) or "anything"))
print("Notices of the C library parts linked into this program (PS5 payload SDK, https://github.com/ps5-payload-dev/sdk;")
print("as a whole GPL-3.0-or-later, see LICENSE-GPL-3.0.txt).")
for text, files in found.items():
    print("\n" + "=" * 100 + "\n" + ", ".join(files) + "\n" + "-" * 100 + "\n" + text)
