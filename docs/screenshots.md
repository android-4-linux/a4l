<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Provenance: original a4l documentation; Weston's command line and its weston-screenshooter
     client (MIT). No GPL-3.0 sources. -->

# Taking a picture of a running app

There are two ways, and they capture different things.

| | `tools/shot-app.sh` | `weston-screenshooter` |
|---|---|---|
| Captures | The frame a4l drew with Skia | The compositor's whole output |
| Needs from the compositor | Nothing | Weston, started with `--debug` |
| Native GL apps (games, Flutter) | No | Yes |
| Subsurfaces (a video `SurfaceView`) | No | Yes |

## The frame a4l drew: `shot-app.sh`

```sh
tools/shot-app.sh app.apk /tmp/app.png wayland-1
```

It runs the app on the GPU present path against the compositor named by the third argument,
waits for the first presented frame, and saves what a4l's Skia surface held. It works on any
compositor, because the picture does not come from the compositor. `ACL_SHOT_SETTLE` is the
number of seconds it waits (default 20).

An app that draws with its own GL (a game, a Flutter app) renders with Mesa straight to the
`wl_surface`, so a4l has no frame to save. Use the compositor for those.

## The compositor's output: headless Weston

Start Weston with no display, on its own socket, **with `--debug`**:

```sh
weston --debug --backend=headless --renderer=gl --shell=kiosk \
       --width=1920 --height=1080 --socket=a4l-shot --idle-time=0 &
```

`--debug` is what lets `weston-screenshooter` capture. Without it the tool still writes a PNG, and
the PNG is blank. `--idle-time=0` keeps Weston sending frame callbacks; a compositor that goes
idle stops the app's drawing with it. `--shell=kiosk` gives the app the whole output.

Run the app on that socket:

```sh
export ACL_ART_HOME=<aosp>/out/host/linux-x86
WAYLAND_DISPLAY=a4l-shot ACL_PRESENT_GPU=1 ACL_RUN_TIMEOUT=0 tools/run-apk.sh app.apk --present &
```

Then take the picture. It lands in the current directory as `wayland-screenshot-<date>.png`:

```sh
WAYLAND_DISPLAY=a4l-shot weston-screenshooter
```

The same works on a board with `--backend=drm` in place of `--backend=headless`. The picture is
in the panel's native orientation, so a rotated output comes out rotated.

`--debug` opens Weston's debug protocols to every client on that socket. Use it on a socket you
made for the purpose, not on a session other people's programs connect to.

## To press a button first

A headless compositor has no pointer. `ACL_TEST_TAP=x,y,frame` has a4l deliver a tap at that
position once that many frames have been presented (120 when left out). With `ACL_TEST_MS=1` the
third number is milliseconds since start. Several taps are separated by `;`:

```sh
ACL_TEST_MS=1 ACL_TEST_TAP="685,805,25000;1152,722,31000"
```

Two fingers that spread or close are `ACL_TEST_PINCH=x,y,from,to,frame`: either side of `x,y`,
`from` pixels apart at first and `to` at the end. A sixth number turns them by that many
degrees.

Both are test aids, set at launch, and go through the same input path as a touch from the
compositor.

## What not to check in

A screenshot carries the app's own artwork. `docs/app-corpus-status.md` explains why pictures of
GPL-3.0 apps are not checked in to this Apache-2.0 tree.
