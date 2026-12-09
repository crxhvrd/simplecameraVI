# Simple Camera for ViceHook and VISE

A free camera and camera-sequence tool, as a plugin for
[ViceHook](https://github.com/ACDevkit/Kerosene/tree/main/sdk/vicehook) or
[VISE](https://github.com/letilav0/VISE) (VI Script Extender). A port of
[Simple Camera](https://github.com/crxhvrd/simplecamera).

## Features

- **Free Camera**: fly anywhere, with roll, FOV zoom, drone-style physics, camera shake, and follow (player or
  player's vehicle, optionally bolted on). The player is held in place, and keyboard, mouse and pad input are
  kept from the game while you fly (Allow Player Movement turns that off).
- **IGCS Connector**: the camera talks to the [IGCS Connector](https://github.com/FransBouma/IgcsConnector)
  ReShade add-on for IgcsDOF depth of field and high-resolution shots.
- **Camera Sequence**: keyframes on a timeline with easing, linear or spline paths, effect events (shake), entity
  locks, timing tools (close loop, distribute, scale, bake), and named sequences saved as JSON.
- **Vehicle Clips**: drive a car to record its path, then replay it on the sequence timeline, on the same car or a
  spawned copy. Replay modes: Physics, Exact without collision, Exact with collision.
- **Render to Images**: plays the sequence in slow motion and saves every frame (PNG or JPEG) through ReShade, with
  optional motion blur from averaged sub-frames.
- **World**: freeze the world (time scale or full pause), slow motion, time of day and time-lapse, weather, hide the
  player, stream the world around the camera, info overlay.

## Requirements

- ViceHook (its `mods` folder set up) or VISE (its `plugins` folder set up).
- Optional, for IGCS depth of field and Render to Images: ReShade with add-on support, the IGCS Connector add-on and
  the IgcsDOF shader. Render to Images needs the IgcsConnector build from
  [Simple Camera](https://github.com/crxhvrd/simplecamera), which adds the frame-capture channel.

## Install

There are two builds of `SimpleCamera.asi`, one per hook:

- **ViceHook**: copy it into ViceHook's `mods` folder.
- **VISE**: copy the VISE build into VISE's `plugins` folder.

Use the build that matches your hook, and only one of them. Settings are saved to `SimpleCamera.ini` next to it,
sequences to `SimpleCamera_Sequences\` and renders to `SimpleCamera_Captures\`.

## Controls

| Keyboard | Pad | |
|---|---|---|
| F1 | LB + RB | open / close the menu |
| Arrows, Enter, Backspace | D-pad, A, B | menu navigation |
| W A S D | left stick | move |
| Space / Ctrl | RT / LT | up / down |
| Shift / Alt | | faster / slower |
| Mouse, arrows | right stick | look |
| Q / E | LB / RB | roll |
| + / - | D-pad up / down | zoom |
| F | | freeze the world |
| K / P / O / N | | sequence: add keyframe / play-pause / stop / next keyframe |
| | LB + B | leave the camera |
| Backspace | B | cancel a render |

Every key can be changed in `SimpleCamera.ini` (`[Keys]`, Windows virtual-key codes).

## Building

Visual Studio 2022 with the C++ desktop workload.

- `build.bat`: the ViceHook plugin, `build\SimpleCamera.asi`. `build.bat deploy` also copies it into the folder in
  the `LARP_MODS` environment variable.
- `build.bat vise`: the VISE plugin, `build\vise\SimpleCamera.asi`.

Both builds share every source file. `src/vise/` provides the ViceHook functions Simple Camera uses on top of VISE's
C ABI: the script loop, native calls, the 2D overlay, keys and vehicle spawning.

## Credits

- ViceHook SDK and the weather list: [Kerosene](https://github.com/ACDevkit/Kerosene) (MIT). The VISE build's
  overlay is adapted from ViceHook's.
- VISE C ABI header: [VISE](https://github.com/letilav0/VISE) (MIT).
- Natives: the NativeDB of [ScriptHook VI](https://github.com/modpapi/scripthook-vi) (CC BY 4.0).
- IGCS Connector and IgcsDOF: Frans Bouma (Otis_Inf).

See `THIRD_PARTY_NOTICES.txt`.

## License

MIT, see `LICENSE`.
