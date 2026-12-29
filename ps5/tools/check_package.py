#!/usr/bin/env python3
"""check_package.py <title>/build/app/<titleId>: what must not be in a package, before it goes anywhere.

Only the files a package has; no game data (disc images, PSP programs, saves); no home folder, private address or
e-mail of the developer; every licence text there and not empty. Words of the developer's own (names, one per line) come
from tools/identity.local, which is not in git. The game's own recompiled code is inside eboot.bin and not told here."""
import os
import re
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
FILES = re.compile(r"(eboot\.bin|tile\.elf|icon\.png|build-id\.txt|licenses/[^/]+|sce_module/libc\.prx|sce_sys/(param\.json|icon0\.png|pic0\.dds)|testdata/fonts/.+)")
LICENCES = ("LICENSE-GPL-3.0.txt", "SOURCES.txt", "MHForever-THIRD_PARTY.md", "libc-LICENSES.txt", "LLVM-runtime-LICENSE.txt", "Mesa-MIT.txt",
            "FFmpeg-LICENSE.txt", "FFmpeg-SOURCE.txt", "zlib-LICENSE.txt", "stb-LICENSE.txt", "enet-LICENSE.txt", "cityhash-LICENSE.txt",
            "PBRify-LICENSE.txt")
FOUND = {
    "home folder": rb"/(Users|home)/[a-z][a-z0-9_-]+/",
    "private address": rb"(?<![\d.])(192\.168|10\.\d{1,3}|172\.(1[6-9]|2\d|3[01]))\.\d{1,3}\.\d{1,3}(?![\d.])",
    "game data": rb"\APSP GAME|\ACISO|\A~PSP|\A.{32769}CD001|\A\x00PSF.{0,4096}SAVEDATA",
}

app = sys.argv[1]
own = os.path.join(ROOT, "tools", "identity.local")
if os.path.exists(own):
    for word in open(own, encoding="utf-8").read().split("\n"):
        if word.strip() and not word.startswith("#"):
            FOUND["own word"] = FOUND.get("own word", rb"(?!)") + rb"|(?<![A-Za-z])" + re.escape(word.strip().encode()) + rb"(?![A-Za-z])"
else:
    print("note: no tools/identity.local, own names are not looked for")
bad = 0
for folder, _, names in os.walk(app):
    for name in names:
        path = os.path.join(folder, name)
        rel = os.path.relpath(path, app)
        data = open(path, "rb").read()
        if not FILES.fullmatch(rel):
            print("not a package's file:", rel)
            bad += 1
        if rel == "sce_sys/pic0.dds" and (len(data) != 148 + 3840 * 2160 or data[:4] != b"DDS " or data[84:88] != b"DX10" or data[128] != 98
                                          or data[12:20] != (2160).to_bytes(4, "little") + (3840).to_bytes(4, "little")):
            print("not the home screen's format (tools/make-background.c):", rel)
            bad += 1
        for what, pattern in FOUND.items():
            hit = re.search(pattern, data, re.S)
            if hit:
                print(f"{what} in {rel} at {hit.start()}")
                bad += 1
if os.path.exists(os.path.join(app, "tile.elf")): # the tile gets its own icon back from icon.png
    icons = [open(p, "rb").read() if os.path.exists(p) else b"" for p in (os.path.join(app, "icon.png"), os.path.join(app, "sce_sys", "icon0.png"))]
    if not icons[0].startswith(b"\x89PNG") or icons[0] != icons[1]:
        print("icon.png is not the package's icon (sce_sys/icon0.png)")
        bad += 1
for name in LICENCES:
    path = os.path.join(app, "licenses", name)
    if not os.path.exists(path) or os.path.getsize(path) < 200:
        print("licence missing or empty:", name)
        bad += 1
print("package check:", f"{bad} finding(s)" if bad else "clean")
sys.exit(1 if bad else 0)
