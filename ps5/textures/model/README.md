# The network that sharpens the disc's textures

`pbrify-v3.bin`: the weights of 4x-PBRify_RPLKSRd_V3 by Kim2091 (https://github.com/Kim2091/Kim2091-Models/releases/tag/4x-PBRify_RPLKSRd_V3,
CC0-1.0: `LICENSE`), a network trained on game textures. Made by `convert.py` from the release's `4x-PBRify_RPLKSRd_V3.pth` (SHA-256
`1325a08842ebfc18aea90e71594aa9b9e82b9c7e16321dccf5b757884a22daf1`): the same weights as half floats. SHA-256
`756480ddb0f4beb18c20cb499ef4ae187f62353507c64c35aa9dbff7c4c1aa51`. `../upscale_net.cpp` reads it.

`bhi-small.bin`: the weights of 4xBHI_realplksr_dysample_real by Philip Hofmann (Phhofm, https://github.com/Phhofm/models/releases/tag/4xbhi_realplksr), licensed under CC BY 4.0
(https://creativecommons.org/licenses/by/4.0/), changed only in form by `convert.py`: half floats, from the release's safetensors file (SHA-256
`e4cbccc2e3c1890c4f5268f575ad1aee2e224cf3f37e2fc74451eb5bfa6a75c2`). SHA-256 `4bdc1737911b2016450de053709032c14bcc4049e9194f6c3a4ce983a128f0dc`.
The same network with other weights: the textures go through it first, are halved and go through `pbrify-v3.bin` then, eight times as large in the end.
Those in `../once_only.hpp` (skies, fog, stars, the hunter's skin) go through `pbrify-v3.bin` alone.
