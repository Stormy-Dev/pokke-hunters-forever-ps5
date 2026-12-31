#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# convert.py <4x-PBRify_RPLKSRd_V3.pth> <pbrify-v3.bin>: the network's weights as half floats, one after the other in the order
# upscale_net.cpp reads them, after eight bytes that name the format. Needs torch.
import sys

import torch

BLOCKS = 28
if sys.argv[1].endswith(".safetensors"):
    from safetensors.torch import load_file
    d = load_file(sys.argv[1])
else:
    d = torch.load(sys.argv[1], map_location="cpu", weights_only=True)
for key in ("params_ema", "params", "state_dict"):
    if key in d:
        d = d[key]
        break
names = ["feats.0"]
for b in range(1, BLOCKS + 1):
    names += [f"feats.{b}.{n}" for n in ("channel_mixer.0", "channel_mixer.2", "lk.conv", "attn.f.0", "refine", "norm")]
names += [f"feats.{BLOCKS + 2}", "to_img.offset", "to_img.scope", "to_img.end_conv"]
out, used = b"MHFNET2\0", set()
for name in names:
    for part in ("weight", "bias"):
        key = f"{name}.{part}"
        if key not in d:
            assert key == "to_img.scope.bias", key
            continue
        used.add(key)
        v = d[key].float()
        assert v.abs().max() < 65504, key
        out += v.half().contiguous().numpy().tobytes()
# Where the four by four places start is the same for every such network: upscale.comp works it out.
h = (torch.arange(4) - 1.5) / 4
start = torch.stack([h.repeat(4, 1), h.repeat(4, 1).T]).repeat(1, 4, 1).reshape(1, -1, 1, 1)
assert torch.equal(d["to_img.init_pos"].float(), start)
rest = set(d) - used - {"to_img.init_pos", "dysample"}
assert not rest, rest
open(sys.argv[2], "wb").write(out)
print(len(names), "layers,", len(out), "bytes")
