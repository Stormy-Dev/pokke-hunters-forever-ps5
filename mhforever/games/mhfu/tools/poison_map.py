# SPDX-License-Identifier: GPL-3.0-or-later
"""Resolve two read-only observations around the quest's poison HP write."""
import hashlib
from pathlib import Path
import re
import subprocess


def resolve(region, overlays, tool):
    """The region map with the observations; `tool`: the program mhfu_find_poison."""
    # Use the selected release's committed identification data, never a PC
    # from another edition. A new or modified quest overlay needs review.
    manifest = (region / "overlays.toml").read_text(encoding="utf-8")
    rows = [r for r in manifest.split("[[overlay]]") if re.search(r'^name\s*=\s*"game_task\.ovl"', r, re.M)]
    if len(rows) != 1:
        raise ValueError("missing or ambiguous quest overlay")
    fields = dict(re.findall(r'^(\w+)\s*=\s*"?([0-9a-fA-FxX]+)"?\s*$', rows[0], re.M))
    base = int(fields.get("load_address", "0"), 0) + 64
    size = int(fields.get("text_size", "0"), 0)
    path = Path(overlays) / "game_task.ovl"
    if (not 0x08800000 <= base <= 0x0a000000 - size or (base | size) & 3 or size < 12 or
            not size + 64 <= path.stat().st_size == int(fields.get("size", "0"), 0)):
        raise ValueError("unexpected quest overlay dimensions")
    data = path.read_bytes()
    if data[:4] != b"MWo3" or hashlib.sha256(data).hexdigest() != fields.get("sha256"):
        raise ValueError("quest overlay does not match this edition")
    found = subprocess.run([*tool, str(path), "64", str(size)], capture_output=True, text=True)
    if found.returncode:
        raise ValueError(found.stderr.strip())
    index, actor = map(int, found.stdout.split())
    pc = base + 4 * index
    original = (region / "symbols.toml").read_text(encoding="utf-8")
    busy = {int(v, 0) for v in re.findall(r'"game_task\.ovl\s+(0[xX][\da-fA-F]+|\d+)\s', original)}
    if pc in busy or pc + 4 in busy or original.count("[patches]") != 1:
        raise ValueError("poison observation conflicts with an existing patch")
    text, n = re.subn(r"^mh_damage_poison_reg\s*=\s*0\b", f"mh_damage_poison_reg = {actor}", original, flags=re.M)
    if n != 1:
        raise ValueError("missing poison register entry")
    return text.replace("[patches]", '[patches]\n'
                        f'mh_poison_before = "game_task.ovl 0x{pc:08X} call"\n'
                        f'mh_poison_after = "game_task.ovl 0x{pc + 4:08X} call"')
