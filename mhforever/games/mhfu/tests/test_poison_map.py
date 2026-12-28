# SPDX-License-Identifier: GPL-3.0-or-later
"""Synthetic instructions and local metadata only. No game files."""
import hashlib
from pathlib import Path
import runpy
import struct
import sys
import tempfile
import unittest

root = Path(__file__).resolve().parents[1]
mapper = runpy.run_path(str(root / "tools/poison_map.py"))
compile_game = runpy.run_path(str(root / "tools/prepare.py"))["compile_game"]
resolve = mapper["resolve"]


def sample(reg=19):
    def ref(op, offset):
        return (op << 26) | (reg << 21) | (2 << 16) | offset
    return [ref(37, 0x454), ref(33, 0x452), ref(41, 0x452),
            ref(33, 0x2e4), 35, ref(41, 0x2e4), 0]


class PoisonMap(unittest.TestCase):
    def test_local_map(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            code = sample()
            data = b"MWo3" + bytes(60) + struct.pack("<7I", *code)
            task = folder / "game_task.ovl"
            task.write_bytes(data)
            (folder / "overlays.toml").write_text(
                '[[overlay]]\nname = "game_task.ovl"\nload_address = 0x08900000\ntext_size = 28\n'
                f'size = {len(data)}\nsha256 = "{hashlib.sha256(data).hexdigest()}"\n', encoding="utf-8")
            path = folder / "symbols.toml"
            for disc in ("ULES01213", "ULUS10391", "ULJM05500", "ULJM05500-FUC"):
                symbols = (root / "regions" / disc / "symbols.toml").read_text(encoding="utf-8")
                path.write_text(symbols, encoding="utf-8")
                mapped = resolve(folder, folder, tool)
                self.assertIn('mh_poison_before = "game_task.ovl 0x08900054 call"', mapped)
                self.assertIn('mh_poison_after = "game_task.ovl 0x08900058 call"', mapped)
                self.assertIn("mh_damage_poison_reg = 19", mapped)
                self.assertEqual(path.read_text(encoding="utf-8"), symbols)
                self.assertIn("mh_damage_write", mapped)
            # The recompiler gets the map with the observations; the code is recorded with the map as it is in the repository.
            region = folder / "maps" / "ULES01213"
            region.mkdir(parents=True)
            (region / "symbols.toml").write_text(symbols, encoding="utf-8")
            (region / "overlays.toml").write_text((folder / "overlays.toml").read_text(encoding="utf-8"), encoding="utf-8")
            recompiler = ("import shutil; shutil.copyfile(sys.argv[2], sys.argv[3] + '/used.toml'); "
                          "shutil.copyfile(sys.argv[2], sys.argv[3] + '/mhfu_symbols.toml')")
            command = [sys.executable, "-c", "import sys; sys.argv = [sys.argv[0], *sys.argv[2:], sys.argv[1]]; " + recompiler, tmp]
            compile_game(command, region, folder, tmp, tool)
            self.assertIn("mh_poison_before", (folder / "used.toml").read_text(encoding="utf-8"))
            self.assertEqual((folder / "mhfu_symbols.toml").read_text(encoding="utf-8"), symbols)
            path.write_text(symbols + '\nother = "game_task.ovl 0x08900058 call"\n', encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "conflicts"):
                resolve(folder, folder, tool)
            path.write_text(symbols, encoding="utf-8")
            task.write_bytes(data[:-1] + b"\x01")
            with self.assertRaisesRegex(ValueError, "does not match"):
                resolve(folder, folder, tool)


if __name__ == "__main__":
    tool = [sys.argv.pop()]  # mhfu_find_poison
    unittest.main()
