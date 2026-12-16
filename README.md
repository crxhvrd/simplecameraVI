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
- **Phone Camera**: use an Android phone as a handheld camera. Walk, turn and tilt the phone and the in-game camera
  follows (AR tracking through Chrome); record takes straight into camera sequences. See [Phone Camera](#phone-camera).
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
| F1 | RB + D-pad Right | open / close the menu |
| Arrows, Enter, Backspace | D-pad, A, B | menu navigation |
| W A S D | left stick | move |
| Space / Ctrl | RT / LT | up / down |
| Shift / Alt | | faster / slower |
| Mouse, arrows | right stick | look |
| Q / E | LB / RB | roll |
| + / - | D-pad up / down | zoom |
| F | | freeze the world |
| K / P / O / N | | sequence: add keyframe / play-pause / stop / next keyframe |
| Backspace | B | cancel a render |

Every key can be changed in `SimpleCamera.ini` (`[Keys]`, Windows virtual-key codes). RB + D-pad Right is the only
controller combo. While the menu is open, the D-pad, A, B and the arrow keys are kept from the game.

## Phone Camera

Turns an Android phone into a handheld camera: Simple Camera serves a small web page, Chrome on the phone runs an AR
session (ARCore), and the phone's position and rotation drive the free camera. Moves you make can be recorded as a
camera sequence and rendered like any other.

**You need**

- An Android phone with Google Play Services for AR (ARCore) and Chrome. iPhones are not supported: Safari has no
  WebXR AR.
- The phone and the PC connected one of the two ways below. Chrome only allows AR on a secure page, which is why a
  plain `http://<PC address>` doesn't work without one of them.

**Connect over USB (recommended)**

1. On the phone: Settings → About phone → tap **Build number** 7 times, then Settings → System → Developer options →
   **USB debugging** on.
2. On the PC: install Google's [SDK Platform-Tools](https://developer.android.com/tools/releases/platform-tools)
   (for `adb`), plug the phone in and allow USB debugging on the phone when it asks.
3. Run, on the PC (again each time you reconnect the cable):

   ```
   adb reverse tcp:8790 tcp:8790
   ```

4. In Chrome on the phone open `localhost:8790`.

**Or connect over Wi-Fi**

1. In the menu: **Phone Camera → Allow Wi-Fi Connections** on, then **Save Settings**. Allow the game through the
   Windows firewall on private networks if asked.
2. In Chrome on the phone open `chrome://flags`, find **Insecure origins treated as secure**, enter
   `http://<your PC's local IP>:8790`, set it to Enabled and relaunch Chrome.
3. Open `http://<your PC's local IP>:8790` on the phone (same Wi-Fi network as the PC).

**Use it**

1. Turn on Free Camera (or Camera Sequence) in the game.
2. On the phone tap **Start phone camera** and hold the phone in landscape. The camera keeps its current view; the way
   the phone points becomes straight ahead.
3. Move the phone. On its screen:

   | | |
   |---|---|
   | Red button | record a take / stop. It is saved as a new sequence, `Phone take N` |
   | HOLD (press and hold) | the camera stays put while you reposition; on release it carries on from there |
   | Recenter | the way the phone points now becomes straight ahead |
   | FOV slider | field of view |
   | 1x ... 25x | movement scale: in-game metres per metre you move the phone |
   | Level | keep the horizon level |
   | Walk / Aim only | Aim only: the phone just rotates the camera and WASD / the left stick move it |
   | Exit | end the AR session; mouse and keyboard take over again |

4. Play or render the take from **Camera Sequence** like any other sequence.

The same settings are in the menu under **Phone Camera** (and `[Phone]` in `SimpleCamera.ini`): movement mode,
movement scale, smoothing, level horizon, zoom from phone, roll correction, record rate, stream buffer, port.

**Tips**

- AR tracking follows what the phone's back camera sees. Point it at a lit, detailed room, not at your monitor (a
  moving game image confuses it) and not at a blank wall. In a dark room, or at the desk, use **Aim only**: rotation
  comes from the gyroscope and needs no light.
- "AR tracking lost" on the phone means the position is unknown for a moment; the camera holds its position meanwhile
  and doesn't jump when tracking returns.
- On a shaky Wi-Fi connection the stream is buffered automatically (up to 250 ms) and a stalled connection holds the
  shot instead of lurching. USB is the steadiest.
- If the picture comes out rotated by 90°, set **Phone Camera → Roll Correction**.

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
