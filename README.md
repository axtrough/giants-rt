# Skylanders: Giants, ray traced

Skylanders: Giants (Xbox 360, 2012) as a native Windows game with a new Direct3D 12 renderer: every light is ray traced.
The game's own code runs, recompiled; the picture is drawn anew from its models, textures and lights.

Private repository, work in progress. You bring your own disc; nothing of the game is in here.

## Play it

You need Windows 10 or 11, a graphics card with DirectX 12 ray tracing (made and tested on a Radeon RX 9070 XT), your own
**North American Xbox 360 disc** as an ISO or a folder, and about 15 GB of space.

1. Get the code into a short path, such as `C:\giants` (you need access to both private repositories, this one and
   [giants-raytracing](https://github.com/axtrough/giants-raytracing), which holds the SDK):

   ```
   git clone https://github.com/axtrough/giants-rt.git C:\giants
   ```
2. Drop your disc (the `.iso`, or its folder) on **`setup.bat`**. It tells you which tools are missing and how to install them,
   gets the libraries, checks the disc and builds the game. The first time took 6 minutes on a fast PC, longer on others; stopped in between, just run it again.
3. Start **`play.bat`**.

To update: `git pull`, then `setup.bat` again.

## Keys

| | Controller | Keyboard |
|---|---|---|
| Settings (ray tracing, FSR, HDR, everything else) | Back + RB | F4 |
| Put figures on the portal, no real one needed | Guide, or Back + Start | F6 |
| Game's textures / HD pack / first pack | | F1 |
| Save the picture and its scene, to report what looks wrong | | F7 |

HDR: turn it on in Windows and in F4 > Ray tracing, restart, then "Calibrate HDR" there.

## What the renderer does

- Sun shadows, sky light and bounced light, all traced; lamps, fire, eyes and crystals light what is around them
- Mirrors in water, metal, gems and eyes; relief on stone and wood
- AMD FSR for smooth edges, FSR Ray Regeneration for calm light (Radeon RX 9000), HDR
- HD textures and material maps, made on your PC from your own disc:
  [texture pack](tools/texture_pack/README.md), [material maps](tools/material_maps/README.md) (optional)

## How far it is

The tutorial level has been looked at closely, the other levels hardly. Known faults and measurements:
[docs/native-renderer.md](docs/native-renderer.md); what each session did: [docs/STATUS.md](docs/STATUS.md).

## For changing it

| Where | What |
|---|---|
| `src/hooks/native_renderer.cpp` | the renderer: draws, materials, what follows the scene |
| `src/hooks/native_shadows.cpp`, `src/hooks/shaders/native_light.hlsl` | the ray scene and the traced light |
| `src/hooks/native_upscaler.cpp` | AMD's FSR and Ray Regeneration |
| `src/hooks/native_frame_capture.cpp` | what is taken from the running game |
| `tools/frame_replay` | draws a saved scene without the game, for trying things out and measuring |
| `thirdparty/rexglue-sdk` | the recompiler and its runtime, branch `dxr-prototype` of giants-raytracing |

After a change, `setup.bat` builds it. More: [docs/development.md](docs/development.md).

## Built on

[GiantsRecomp](https://github.com/tsapZ/GiantsRecomp) by tsapZ (its own [README](docs/GiantsRecomp.md)),
[rexglue-sdk](https://github.com/tsapZ/rexglue-sdk) and [skylanders-portal](https://github.com/tsapZ/skylanders-portal), findings of
[TheBiemGamer's GiantsRecomp](https://github.com/TheBiemGamer/GiantsRecomp), AMD's FidelityFX SDK. Licences: [LICENSE](LICENSE) and
those beside each part. Unofficial fan project, not affiliated with Activision or Toys for Bob.
