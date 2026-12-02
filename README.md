![Ninja Gaiden Black Recompiled](docs/images/banner.png)

# Ninja Gaiden Black VR for the Steam Frame

This is my VR port of Ninja Gaiden Black (Xbox, 2005) for the Steam Frame. It's a personal project that I'm putting up in case it's useful to someone. Don't expect much support.

It's built on [gamboozino/ngbrecomp](https://github.com/gamboozino/ngbrecomp), a PC port that statically recompiles the game's own code and draws it with a Vulkan renderer. All the hard work of getting the game running natively is theirs. My changes sit on top: a native Linux arm64 build for the Frame, and a VR title that draws the game in stereo through OpenXR. The original README is kept in [docs/UPSTREAM_README.md](docs/UPSTREAM_README.md). It covers the flat PC, Android and macOS builds, and its settings, mods and build notes still apply.

The recompiler and Xbox runtime underneath is [xboxrecomp](https://github.com/sp00nznet/xboxrecomp) by sp00nznet, vendored in `xboxrecomp/` with this port's changes.

## Install

Download `NinjaGaidenBlackVR-v0.1.0-SteamFrame-install.zip` from the [latest release](https://github.com/astromaddie/ngb-vr/releases/latest). It's a full build, with nothing from the disc in it. You need your own disc image of the USA Xbox release (title ID `5443000D`). Unzip it and run this on the Frame (Desktop Mode terminal or SSH):

```sh
bash install-ngb-vr.sh --disc /path/to/your.iso
```

Or run `bash install-ngb-vr.sh --frame steamos@frame.local --disc /path/to/your.iso` from a computer that can SSH to the Frame. It adds Ninja Gaiden Black and Ninja Gaiden Black VR to your library. Start the flat one once first, since it installs the game files from your disc image. The release notes have the rest.

## What the Frame build does

There are two titles. `NGBFrame` is the flat game running natively on the Frame under Steam Linux Runtime 4. `NGBFrameVR` is the VR one.

In VR:

- Ryu's world is drawn in stereo at the Frame's recommended eye size (1728x1728 per eye), from the game's own camera and your tracked head. The game keeps its 60 Hz clock. The eyes are drawn at the display rate, and motion between game frames is interpolated at the predicted display time.
- The HUD sits on its own layer about 1.5 m out, following your head's yaw and pitch but not its roll.
- Menus, title screens, chapter cards and loading screens show on a panel 2 m away. Movies and in-engine cutscenes play on a stereo cinema 3 m out and 3.6 m wide, with the stereo fitted to each shot so close-ups don't pop out of the screen.
- The Frame controllers feed Xbox port 0 through OpenXR directly, with rumble on both. Holding Left View for a second recentres.
- The Quick Menu (the d-pad weapon and item menu from upstream) is on by default.

The game's camera angles and height stay as they are.

## What you need

- A Steam Frame.
- Your own copy of the game: the retail USA disc (NTSC-U, title ID `5443000D`). The repo and the packages have no game data in them. The game installs from your disc image the first time it runs.
- A Linux or WSL machine to build on. The build cross-compiles with Zig 0.16 against Valve's Steam Runtime ARM64 sysroot.

## Building from source

The release above is the easy way. The short version, from WSL or Linux:

```sh
xboxrecomp/third_party/fetch.sh
tools/pipeline.sh /path/to/NinjaGaidenBlack.iso
NGB_FRAME_ZIG=/path/to/zig-0.16/zig tools/steam_frame/build.sh --vr
tools/steam_frame/frame.sh vr-install ~/build/ngb-frame/package/NGBFrameVR-<build-id>
```

The pipeline turns your disc into C in `src/recomp/gen`, which git ignores. The Frame helper expects a booking script because I share the Frame between projects, so read the install section of the docs before you run it.

The full steps, the diagnostics switches and the measurements are in [docs/STEAM_FRAME.md](docs/STEAM_FRAME.md). How the stereo renderer works is in [docs/VR_ARCHITECTURE.md](docs/VR_ARCHITECTURE.md).

## Controls

| Frame Control | Xbox Input |
| --- | --- |
| Right A, B, X, Y | A, B, X, Y |
| Left D-Pad | D-Pad |
| Left Stick | Left Stick, Including Click |
| Right Stick | Right Stick, Including Click |
| Left Trigger, Right Trigger | Left Trigger, Right Trigger |
| Left Bumper | Black |
| Right Bumper | White |
| Right Menu | Start |
| Left View, Short Press | Back (B in Menus) |
| Left View, Hold for 1 s | Recentre |

The grips aren't bound to anything.

## What doesn't work yet

- The arcade Ninja Gaiden programs (`NinjaTrilogy`, `NinjaTomoe`) aren't in the Frame package yet.
- The menu panel is always 16:9, so the game's 4:3 mode would need its shape.
- There's no VR settings page. World scale and the other VR options are startup environment variables for now.
- Turning your head fills in the world the game culled, but characters behind you, enemies included, still aren't drawn, because the game updates them in the same pass that queues them.
- The bow crosshair layer needs a proper check in first person.
- Heat and renderer hitches can still pull the frame rate down in long sessions. [docs/VR_ARCHITECTURE.md](docs/VR_ARCHITECTURE.md) has the numbers and what's left.

## License

The project is GPL-3.0-or-later, same as upstream: the text is in [LICENSE](LICENSE). `xboxrecomp/` keeps its MIT license, and the parts the game is built from keep their own. See [THIRD_PARTY.md](THIRD_PARTY.md). My small `sfvr` helper in `src/vr/sfvr` is MIT.
