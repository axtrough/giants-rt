<p align="center"><img src=".github/images/giants-rt.svg" alt="Giants RT: Skylanders Giants recomp with ray tracing" width="720"></p>

<h1 align="center">Giants RT: Skylanders Giants Recomp with Ray Tracing</h1>

<p align="center"><b>Skylanders: Giants on PC, with every light ray traced.</b><br>
The 2012 Xbox 360 game runs natively on Windows; a new Direct3D 12 renderer draws the whole picture.</p>

![Tree Rex on an island above the clouds, drawn by the new renderer](.github/images/tree-rex.jpg)

## Why I made this

I wanted to see how Skylanders Giants could look as a true remake. So I had a little fun.

Giants RT is an unofficial PC port of Skylanders: Giants: a static recompilation (recomp) of the Xbox 360 game, not an emulator, with
raytracing in place of the old lighting. It is not a filter over the old picture. The game's own code runs, recompiled for PC, and the renderer draws every frame anew from
the game's models, textures and lights: the eyes glow, the gem lights the grass, the lamp lights the room.

| The original | The new renderer |
|---|---|
| ![The ship's deck in the original](.github/images/ship-original.jpg) | ![The same moment, ray traced](.github/images/ship-new.jpg) |

| | |
|---|---|
| ![Hot Head's fire on the snow](.github/images/hot-head.jpg) | ![Eye-Brawl on the docks by torchlight](.github/images/eye-brawl.jpg) |
| ![Crusher's crystals above the clouds](.github/images/crusher.jpg) | ![Lightning Rod's sparks light a dark hall](.github/images/lightning-rod.jpg) |
| ![Bouncer under a green sky](.github/images/bouncer.jpg) | ![Swarm before the castle](.github/images/swarm.jpg) |
| ![Spyro in the hall of the winged gates](.github/images/spyro.jpg) | ![Pop Fizz in the evening snow](.github/images/pop-fizz.jpg) |
| ![Prism Break's crystal lights the cave around it](.github/images/cave.jpg) | ![Thumpback at the carnival at night](.github/images/carnival.jpg) |
| ![Lava and crystals light the rock](.github/images/lava.jpg) | ![Lanterns over the graveyard](.github/images/graveyard.jpg) |
| ![Ninjini on the castle island](.github/images/castle.jpg) | ![The settings menu](.github/images/menu.jpg) |

Click a picture for its full 2560x1440. They are moments saved while playing, drawn again by the renderer at its best
settings (native resolution, HD textures, four rays per pixel).

**Work in progress.** You bring your own disc: nothing of the game is in here, and none of it can be asked for here. [Download and play](#download-and-play)

## Download and play

**[Go to the latest release](https://github.com/axtrough/giants-rt/releases/latest)**

1. **Download `GiantsRT.zip`** there and unpack it into a short path, such as `C:\`.
2. **Drag your disc onto `setup.bat`**: the `.iso` file, or the folder with the disc's files.
   It installs what is missing and builds the game. Answer its questions at the start, then leave it alone.
3. **Open `play.bat`.** F4 is the settings, F6 puts figures on the portal; no real portal needed.

If setup stops, open `setup.bat` again: it goes on where it was.

### What you need

| | |
|---|---|
| The game | your own **Xbox 360 disc** of Skylanders: Giants, European or North American, as an ISO or a folder. Wii, PS3 and other versions are different programs and do not work |
| Windows | 10 or 11, with about 30 GB free while it builds |
| Graphics card | DirectX 12 ray tracing. Made and tested on a Radeon RX 9070 XT; NVIDIA and Intel cards have not been tried yet |

### What setup gets for you

You do not have to download any of this yourself. Setup asks before it installs, and skips what you already have.

| | |
|---|---|
| Build tools, all free | Visual Studio Build Tools (C++), Git, CMake, Ninja, LLVM, Python |
| Libraries | the recompiler and the portal, from GitHub |
| AMD FSR (97 MB, optional) | smoother edges and calmer light |
| NVIDIA DLSS (120 MB, optional) | the same for NVIDIA cards; setup asks only if you have one |
| HD textures (optional) | made on your PC from your own disc, see below |
| One Windows setting | Developer Mode: setup opens the page, you turn it on |

### HD textures

Setup asks if you want them; later, open **`hd_textures.bat`**. It makes the textures of your own disc four times as wide and high, and
material maps for relief, roughness and metal. The first levels come first, you can play meanwhile, and close it and go on another time.

| | |
|---|---|
| Time | 4 minutes for a level on a Radeon RX 9070 XT, about 1.5 hours for the whole game (estimated); longer on slower cards |
| Space | about 40 GB |
| Only one level | `hd_textures.bat Level_214_Tutotial_2` (the names are the files in `rom\level`) |

F1 in the game switches them on and off. They are made from the game's pictures: please do not share them.

**Why is there no finished game to download?** The built game contains Activision's code. So your PC builds it from your own disc,
which took 6 minutes on a fast PC once the tools were there, and longer on others.

**Updating:** open a terminal in the folder, type `git pull`, then open `setup.bat` again.

## Keys

| | Controller | Keyboard |
|---|---|---|
| Settings (ray tracing, FSR, HDR, everything else) | Back + RB | F4 |
| Put figures on the portal, no real one needed | Guide, or Back + Start | F6 |
| What is on the portal, take figures off | Back + Y | V |
| Which controller is which player | L3 + R3 | C |
| Game's textures / HD pack / first pack | | F1 |
| Save the whole game, anywhere / load the last save | F4 > Game > Saves | F5 / F9 |
| Saves, with pictures: load, delete, make a new one (it also saves by itself every 5 minutes) | F4 > Game > Saves | L |
| Mark the place where you stand / go back to it | | K / J |
| Save the picture and its scene, to report what looks wrong | | F7 |
| The game's own picture and back, to compare | | Home |
| Step through the debug views | F4 > Developer | Page Down / Page Up |

HDR: turn it on in Windows and in F4 > Ray tracing, restart, then "Calibrate HDR" there.

## What the renderer does

- Sun shadows, sky light and bounced light, all traced; lamps, fire, eyes and crystals light what is around them
- Mirrors in water, metal, gems and eyes; relief on stone and wood
- AMD FSR for smooth edges, FSR Ray Regeneration for calm light and FSR Frame Generation (Radeon RX 9000), Anti-Lag 2, HDR
- NVIDIA DLSS, DLSS Ray Reconstruction, DLSS Frame Generation and Reflex, on NVIDIA cards only: `setup.bat` asks if you want them.
  **Never run on an NVIDIA card yet**
- [HD textures](#hd-textures) and material maps, made on your PC from your own disc

## How far it is

The tutorial level has been looked at closely, of the 18 others the start of each beside the original. For developers, long and
technical: [how the renderer works and its known faults](docs/native-renderer.md), [work log](docs/STATUS.md).

Something looks wrong? Press F7 there and [open an issue](https://github.com/axtrough/giants-rt/issues) with the picture `scene_....bmp`
from the game's folder. Keep the `.frame` file beside it to yourself: it holds parts of the game.

## For changing it

| Where | What |
|---|---|
| `src/hooks/native_renderer.cpp` | the renderer: draws, materials, what follows the scene |
| `src/hooks/native_shadows.cpp`, `src/hooks/shaders/native_light.hlsl` | the ray scene and the traced light |
| `src/hooks/native_upscaler.cpp` | AMD's FSR and Ray Regeneration |
| `src/hooks/native_frame_capture.cpp` | what is taken from the running game |
| `src/menu` | the settings menu |
| `tools/frame_replay` | draws a saved scene without the game, for trying things out and measuring |
| `thirdparty/rexglue-sdk` | the recompiler and its runtime, branch `dxr-prototype` of giants-raytracing |

After a change, `setup.bat` builds it. More: [docs/development.md](docs/development.md).

## Built on

[GiantsRecomp](https://github.com/tsapZ/GiantsRecomp) by tsapZ (its own [README](docs/GiantsRecomp.md)),
[rexglue-sdk](https://github.com/tsapZ/rexglue-sdk) and [skylanders-portal](https://github.com/tsapZ/skylanders-portal), findings of
[TheBiemGamer's GiantsRecomp](https://github.com/TheBiemGamer/GiantsRecomp), AMD's FidelityFX SDK. Licences: [LICENSE](LICENSE) and
those beside each part. Unofficial fan project, not affiliated with Activision or Toys for Bob.
