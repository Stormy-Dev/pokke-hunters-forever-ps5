# Pokke Hunters Forever: build kit

An unofficial fork of [MHForever](https://github.com/Mango77x/MHForever) for a jailbroken PS5. You build the app yourself,
from your own disc image of Monster Hunter Freedom Unite (Europe `ULES01213` or North America `ULUS10391`).

**Modified version**: `mhforever/` is MHForever 0.24.1, changed by Stormy-Dev in December 2026 (a Vulkan renderer with every
feature of the OpenGL one, split screen for up to four players, the PS5 as a platform, and fixes). The changed files differ from
[the original](https://github.com/Mango77x/MHForever/tree/dd4db27ac87f9210313edbe7497e887e1d3db18a); `ps5/` and `toolchain/` are this project's own.

**This kit contains no game data and no game code**, and it does not help you get any.

```sh
git clone https://github.com/Stormy-Dev/pokke-hunters-forever-ps5
cd pokke-hunters-forever-ps5
toolchain/make-app.sh <your image.iso>
```

There is no finished app to download: it would hold the game's code.

What you need, how the app gets onto the console and how to play together: [ps5/README.md](ps5/README.md).

- Report problems [here](https://github.com/Stormy-Dev/pokke-hunters-forever-ps5/issues), not to MHForever: it is not their build. Never attach game files or the app you built.
- Share the kit if you like, never the app you built: it holds code made from your disc.
- License: GPL-3.0 ([LICENSE](LICENSE)); parts by others and their licenses: [mhforever/THIRD_PARTY.md](mhforever/THIRD_PARTY.md),
  [toolchain/THIRD_PARTY.md](toolchain/THIRD_PARTY.md).
- Not affiliated with or endorsed by Capcom or Sony. Monster Hunter is a trademark of Capcom; PlayStation and PS5
  are trademarks of Sony Interactive Entertainment.
- Made with AI assistance (Claude).
