# ThirdGear

A native Linux port for your own copy of **Need for Speed III: Hot Pursuit** (PC, 1998). No Wine, no Proton.

Unofficial. Not affiliated with, or endorsed by, EA. **There is nothing of the game in here**: no game files, no
game code. ThirdGear builds the Linux game on your PC, from your copy, the first time you start it.

![The ThirdGear launcher](docs/thirdgear-launcher.jpg)

**Download:** `ThirdGear.AppImage` from the [Releases page](https://github.com/ottman006/ThirdGear/releases). Make it
executable, start it, choose your game folder, and press Play once it has set itself up.

| By day, with ray tracing | At night, with smooth headlights and glow |
| --- | --- |
| ![A race by day, with ray traced shadows](docs/thirdgear-day.jpg) | ![A race at night](docs/thirdgear-night.jpg) |

![The car menu with Sharp menus on](docs/thirdgear-menus.jpg)

## What you need

- Your own copy of the PC game, with the free [Modern Patch v1.6.1 by VEG](https://veg.by/en/projects/nfs3/) in its
  folder. Other versions of the patch do not work.
- A 64-bit Linux PC with a system from about 2023 or later (glibc 2.38).
- Graphics that do OpenGL 2.1. The Vulkan engine and its effects need Vulkan; ray tracing needs an AMD RX 6000,
  NVIDIA RTX 2000, Intel Arc or newer.

## Tested graphics cards

These were tested by ottman006 on his own PCs.

| Graphics card | The game | Ray tracing | Good to know |
| --- | --- | --- | --- |
| AMD RX 6800 XT | Runs great | Runs | With ray tracing, leave Edge smoothing and Supersampling off: they slow it down a lot |
| NVIDIA RTX 2070 | Runs, OpenGL and Vulkan | Runs | |
| AMD RX 6550 | Runs | Runs | |
| Intel UHD Graphics 630 | Runs, OpenGL and Vulkan | Not supported by the card | With the effects on, set Edge smoothing to 2x or Off |

Something else? Tell us in [Issues](https://github.com/ottman006/ThirdGear/issues) how it runs.

## What it does

**Playing**

- A launcher with settings, a controller test and the game's own music, usable with a controller from start to end.
- Controllers through SDL3, with rumble, and the back buttons of the Steam Controller, Steam Deck, Xbox Elite and
  DualSense Edge. Steering wheels with force feedback.
- Split screen, and LAN play that finds the other players by itself, also over Tailscale.
- A cheat that unlocks all cars and tracks while it is on. Your saves keep only what you really won.

**Graphics**

- Widescreen, any resolution, edge smoothing, sharper roads, FPS counter.
- Two engines: OpenGL, and Vulkan for the effects below.

**Graphics extras.** All are off until you turn them on, and the launcher marks them as experimental.

| Extra | What it does | Engine |
| --- | --- | --- |
| Sharp menus | The cars in the menus at your screen's full resolution, and crisp text and buttons, all the same size as before | Both |
| Supersampling | Cleaner fences, wires and trees. Very heavy | Both |
| Texture packs | Sharper pictures for roads, cars and scenery, made by players | Both |
| Ray tracing | Real shadows from the sun and headlights, police lights on the road, showroom lights on the car in the menus | Vulkan |
| Glow | Headlights, tail lights, police lights, street lamps and the sun glow | Vulkan |
| Colors | Vivid or warm sunset. F10 or the right stick pressed in changes them while you drive | Vulkan |
| Contact shading | Darker where cars meet the road and trees the ground | Vulkan |
| Smooth fog and headlights | Fog fades evenly, and headlights light up the road itself | Vulkan |
| Wet roads | In the rain, roads turn dark and mirror cars, trees and the sky | Vulkan |
| Sun rays | Rays of light fall past trees and hills | Vulkan |
| Speed blur | The edges of the picture streak past the faster you go | Vulkan |

**Looking after itself**

- Tells you when there is a new version and updates itself, only when you say so.
- Keeps everything in one folder that you can see, next to the AppImage, or in the usual Linux place.
- Works with [RecompLauncher](https://recomplauncher.com).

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
