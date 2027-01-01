# ThirdGear

A native Linux port for your own copy of **Need for Speed III: Hot Pursuit** (PC, 1998). No Wine, no Proton.

Unofficial. Not affiliated with, or endorsed by, EA. **There is nothing of the game in here**: no game files, no
game code. ThirdGear builds the Linux game on your PC, from your copy, the first time you start it.

![The ThirdGear launcher](docs/thirdgear-launcher.jpg)

**Download:** `ThirdGear.AppImage` from the [Releases page](https://github.com/ottman006/ThirdGear/releases). Make it
executable, start it, choose your game folder, and press Play once it has set itself up.

## What you need

- Your own copy of the PC game, with the free [Modern Patch v1.6.1 by VEG](https://veg.by/en/projects/nfs3/) in its
  folder. Other versions of the patch do not work.
- A 64-bit Linux PC with graphics that do OpenGL 2.1, and a system from about 2023 or later (glibc 2.38).

## What it does

- A launcher with settings, a controller test and the game's own music, usable with a controller from start to end.
- Controllers through SDL3, with rumble, and the back buttons of the Steam Controller, Steam Deck, Xbox Elite and
  DualSense Edge. Steering wheels with force feedback.
- Widescreen, any resolution, edge smoothing, sharper roads, FPS counter.
- Tells you when there is a new version and updates itself, only when you say so.
- Keeps everything in one folder that you can see, next to the AppImage, or in the usual Linux place.
- Split screen, and LAN play that finds the other players by itself, also over Tailscale.

Playing over Tailscale and with more than two PCs has not been tried yet. Reports are welcome in Issues.

Guide: [docs/release/README-Linux.txt](docs/release/README-Linux.txt). Changes: [CHANGELOG-Linux.txt](CHANGELOG-Linux.txt).

## Building it

GitHub builds it: every change gets a test build under [Actions](https://github.com/ottman006/ThirdGear/actions), and
"Run workflow" there, with a version, makes a release. What is new comes from `CHANGELOG-Linux.txt`.

On your own PC, `packaging/linux/build.sh` makes `ThirdGear.AppImage` and `packaging/linux/check.sh` checks it. Neither
needs a copy of the game.

## Contributors

- **[ottman006](https://github.com/ottman006)**: ThirdGear's author. Direction, design and testing on real hardware.
- **[Claude](https://github.com/claude)** (Anthropic's AI): wrote the Linux port and the launcher with him.

## Credits

- **[NFS3 native port](https://github.com/Buyukcaglar/NFS3) by Onur Buyukcaglar**: the translator, the runtime, the
  renderer and nearly everything that makes the game run. ThirdGear is built on its version 1.4.1. Its own guide,
  for PS3, PS Vita and Windows, is in [docs/README-NFS3.md](docs/README-NFS3.md).
- **VEG** for the Modern Patch. **Americus Maximus** for AZHP. **melroy89** for nfs3-re.
- Everything else used is in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

MIT licence, see [LICENSE](LICENSE). Linux port and launcher © 2026 ottman006.
