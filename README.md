# Thief RT for Mac

**Thief Gold, Thief II: The Metal Age and their fan missions (The Black Parade included), path traced and running natively on Apple silicon Macs.**

Thief RT is [Dark Engine Restored](https://github.com/inkmaker-droid/darkengine), the restoration of Looking Glass's Dark Engine by inkmaker-droid and its contributors, ported to macOS, with a Metal path tracer (RTGL1) and an OpenGL renderer. No Wine, CrossOver or virtual machine: it's a native arm64 app.

| | |
|---|---|
| ![The Black Parade](docs/screenshots/01-black-parade-square.jpg) | ![The Black Parade](docs/screenshots/02-black-parade-street.jpg) |
| ![The Black Parade](docs/screenshots/04-black-parade-cathedral.jpg) | ![Thief Gold](docs/screenshots/05-thief-gold-stained-glass.jpg) |
| ![Thief Gold](docs/screenshots/06-thief-gold-torch-corridor.jpg) | ![Thief Gold](docs/screenshots/10-thief-gold-lava.jpg) |

## Download

**[Latest release (DMG)](https://github.com/loui1989/thief-rt-mac/releases/latest)**. Open it, read *Read Me*, and run *Install Thief RT*.

The app isn't notarised: the first time, macOS refuses to open it. Go to **System Settings → Privacy & Security**, scroll down and click **Open Anyway**.

## What you need

- A Mac with Apple silicon (M1 or later). For ray tracing an M3 or later is recommended (hardware ray tracing).
- macOS 14 or newer.
- Your own copy of the games: **Thief Gold** (or Thief: The Dark Project) and/or **Thief II: The Metal Age**, from Steam or GOG. They are not included. Put the GOG installer in your Downloads (the installer unpacks it into `~/Games`), use a copy installed in a CrossOver, Whisky or Sikarugir bottle (played from there), or copy the game's folder from a Windows install. TFix is not needed.

## Features

- **Path tracing** (RTGL1 on Metal): ray-traced lighting, shadows, reflections, bounce light and god rays, with MetalFX upscaling.
  Quality presets Ultra / High / Medium / Low; dynamic resolution keeps 60 fps. About 60 fps on High (1800p) on an M3 Max.
- **OpenGL renderer** for any Apple silicon Mac: the game's own look with sharper textures, real-time torch and lamp light with shadows, bump maps, an internal-resolution setting and unlocked frame rate.
- **Thief Gold and Thief II HD Mod** support: materials (normal and roughness) are made from the textures the first time you play each level, with Thief II's own surfaces (marble floors, parquet, wallpaper, stained glass, the Mechanists' iron) recognised too.
- **Fan missions** from the game's `FMs` folder, The Black Parade first.
- A **launcher** (game, campaign or fan mission, renderer, quality, OpenGL options) and an **installer** that finds your games and offers to set up The Black Parade and the HD Mod.
- In game, **Cmd+,** or **F10** opens the graphics settings.

### Optional: Thief Gold Remastered (Nightdive's)

If you also have Nightdive's Thief Gold Remastered (its folder, with `thief.kpf` and `base.kpf`), the installer asks which version of Thief Gold you want to play, the Remastered or the original (with the HD Mod, if you have it), and switching is File > Find Games Again. The Remastered is unpacked into `~/Games/Thief Gold Remastered`: Thief Gold with Nightdive's HD textures and models (their BC7 textures are decoded by Thief RT; their HD characters, kept in their own section of each model file, are skinned to the game's skeletons, and talk with their mouth shapes, timed by their lip-sync data), the objects they added to the missions, the restored sound effects, their reworked missions, their HD cutscenes, and their new campaign, The Tarnished Mirror, in Thief Gold's FMs. The original game's scripts (`GEN.OSM`, `CONVICT.OSM`, `MISSnn.OSM`) are copied from Thief Gold (Steam or GOG), which is needed too: the remaster's own are for Nightdive's engine.

Nightdive's menus come with it, with their options: subtitles (dialogue, Garrett's monologue, enemy speech, closed captions and the cutscenes', in the menus' language, and a fan mission's own NewDark subtitles), the voice language (English, French or German speech), the view bob amount, a reticle, and a controller's options (look speeds, inverting, dead zones, swapped sticks, rumble) with its own bindings page; the menus can be gone through with a controller too (the D-pad or left stick, A, B, and the pages' own buttons).

### Optional: the Thief Gold HD Mod

Hand-made HD textures, models and skies for Thief Gold. Download the full installer (`Thief1HDMod1.2.exe`) into your Downloads folder and the Thief RT installer finds it and sets it up (Thief RT brings its own innoextract to unpack it). An `HDMOD` folder copied from a Windows install works too.

- ModDB: https://www.moddb.com/mods/thief-gold-hd-texture-mod
- Nexus Mods: https://www.nexusmods.com/thiefthedarkproject/mods/1

### Optional: the Thief II HD Mod

The same author's HD Mod for Thief II (version 1.0): HD textures, objects, skies and water. Put its full installer in Downloads too; the installer (or the launcher's *File → Find Games Again*) finds it and installs it into Thief II's folder (about 5 GB), with the installer's default animated grass. Its installer is an NSIS one: Thief RT brings its own 7-Zip to unpack it.

- ModDB: https://www.moddb.com/mods/thief-2-hd-texture-mod
- Nexus Mods: https://www.nexusmods.com/thief2/mods/5

## Building from source

`setup.sh` builds everything on an Apple silicon Mac with Xcode's command line tools: it downloads and builds SDL2, libpng, Squirrel, Ogg Vorbis, FFmpeg and OpenAL Soft into `deps/`, then the engine (`src/`) into `Thief RT.app`.

```
bash setup.sh          # build (again: only what changed)
bash run.sh            # play, with the log in logs/thief.log (--gl: the OpenGL renderer)
bash package/make-dmg.sh   # the disk image, in dist/
```

The path tracer is RTGL1's Metal port (see [loui1989/RayTracedGL1](https://github.com/loui1989/RayTracedGL1)) with Thief's changes in `patches/rtgl1-lib`. `setup.sh` builds it from `rtgl1-kit/src/RayTracedGL1` (with SPIRV-Cross and glslang in `rtgl1-kit`) into `rt/bin`; without it, the engine is built with the OpenGL renderer only. The path tracer's run-time files (`rt/`) are also in the release's installer.

## Layout

- `src/`: the engine (the restored Dark Engine with the macOS platform layer, the RTGL1 path tracer backend and the OpenGL renderer), with its history.
- `patches/rtgl1-lib/`: changes to RTGL1 for Thief.
- `package/`: the launcher (AppKit), the installer, the Read Me, credits and `make-dmg.sh`.
- `setup.sh`, `run.sh`: build and run.

## Disclosure

This port was made with an AI coding assistant (Claude, by Anthropic), directed and tested by me. The engine restoration it builds on is AI-assisted too (see `src/README.md`).

## Credits

[Dark Engine Restored](https://github.com/inkmaker-droid/darkengine), the Dark Engine restoration (inkmaker-droid and its contributors) · RTGL1 path tracer (Sultim Tsyrendashiev) · Steam Audio (Valve) · SDL, OpenAL Soft, FFmpeg, Ogg Vorbis, libpng, Squirrel · Thief: The Dark Project, Thief Gold and Thief II (Looking Glass Studios; now Square Enix) · The Thief Gold and Thief II HD Mods (Bentraxx Productions) · The Black Parade and the other fan missions (their authors). Details: `package/CREDITS.txt`.

Thief is a trademark of its owners. This project is not made or endorsed by them, and contains none of the games' data.

## Licence

The engine is built on Dark Engine source code from the unauthorized 2010 source leak. That historical source is still copyrighted by its rights holders and was never released under an open-source licence; no licence to it is granted here. This repository exists for preservation, research and modernization, and you need your own copies of the games to play.

The modernization and porting work (the restoration's contributions, and this port's platform layer, renderers, scripts, launcher and installer) is under the MIT License, as set out in `LICENSE.md` (and the restoration's own `src/LICENSE.md`). RTGL1 is MIT. The libraries keep their own licences (listed in `package/CREDITS.txt`).
