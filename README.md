# Pokke Hunters Forever

[![Get it on RecompStore](https://recompstore.com/assets/press/badge-dark.svg)](https://recompstore.com/game/PPSA91213)

An unofficial fork of [MHForever](https://github.com/Mango77x/MHForever) for a jailbroken PS5. It plays Monster Hunter
Freedom Unite from your own disc image (Europe `ULES01213` or North America `ULUS10391`): put the `.iso` on the console and start the
app; the PS5 translates the game itself.

**Modified version**: `mhforever/` is MHForever 0.26.1, changed by Stormy-Dev in December 2026 (a Vulkan renderer with every
feature of the OpenGL one, split screen for up to four players, the PS5 as a platform, and fixes). The changed files differ from
[the original](https://github.com/Mango77x/MHForever/tree/6fdeddd1bb3e0e70e03def3d93eb7acf2490abe1); `ps5/` and `toolchain/` are this project's own.

**Neither this repository nor the app contains game data or game code**, and they do not help you get any.

```sh
git clone https://github.com/Stormy-Dev/pokke-hunters-forever-ps5
cd pokke-hunters-forever-ps5
toolchain/make-app.sh          # builds the app (Docker), without your disc image
```

1. Copy the app to the console.
2. Put your `.iso` on the console or on a USB drive.
3. Start the app: it finds the image, checks it and translates the game once, in about 12 seconds. Then you play.

What you need, each step in detail and how to play together: [ps5/README.md](ps5/README.md).

- Report problems [here](https://github.com/Stormy-Dev/pokke-hunters-forever-ps5/issues), not to MHForever: it is not their build. Never attach game files or anything from `/data/mhforever/games/`.
- The app and this repository may be shared under the GPL-3 (the app with its source, which is here). Never share the disc image or what the app makes from it on your console.
- License: GPL-3.0 ([LICENSE](LICENSE)); parts by others and their licenses: [mhforever/THIRD_PARTY.md](mhforever/THIRD_PARTY.md),
  [toolchain/THIRD_PARTY.md](toolchain/THIRD_PARTY.md).
- Not affiliated with or endorsed by Capcom or Sony. Monster Hunter is a trademark of Capcom; PlayStation and PS5
  are trademarks of Sony Interactive Entertainment.
- Made with AI assistance (Claude).
