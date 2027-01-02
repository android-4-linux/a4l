<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Provenance: original a4l release notes. No GPL-3.0 sources. -->

# Changelog

Releases are source only. Each is a tag on `main`.

## Unreleased

- `ACL_GPU_DUMP` covers the GL picture of a `SurfaceView` (a game, a map): its frame is written to
  `<file>.plane` beside the window's, and `ACL_GPU_DUMP_ON=<file>` dumps one frame of it once
  `<file>.plane` exists. Only the window's own surface was dumped, with a hole where the game is.
- The on-screen keyboard comes where the compositor missed the first request for it, as KWin 6.8
  does after a start: a4l asks once more when the window kept its size. A tap on a field that has
  the focus asks again too, as on Android. It did nothing, and only leaving the field and coming
  back helped.
- The touchscreen is in the list of input devices, and each touch names it and is a finger's. Only
  a virtual keyboard was there, and an engine that makes its touch input from the list had none.
- The package questions of API 33 with typed flags are answered as the older ones:
  `getServiceInfo`, `getActivityInfo`, `getProviderInfo` and others threw
  `UnsupportedOperationException` (Facebook).
- `PackageManager.getPackageInfo` gives an app its own Activities for `GET_ACTIVITIES`. The list
  was missing, and Unity's notifications failed in a game's setup (Woodoku).
- `Activity.recreate()` makes the Activity again, with its saved state and the objects it keeps.
  It did nothing, and Messenger, whose splash screen calls it to be replaced by the real one,
  stayed on its splash screen.
- An app's content providers start in the order of their android:initOrder, as on Android, and not
  in the manifest's. Reddit's first one waited a minute for one that had not started, and the app
  ended.
- Native code can draw into a SurfaceTexture through its own EGL, as a video player does for a
  TextureView (TikTok's). Its window had the size 0x0 and each frame was refused. The frames go to
  the texture as they are, without a copy.
- An app's thread may ask for the size of a window that is an image reader's or a SurfaceTexture's
  (`ANativeWindow_getWidth`) on arm64. a4l took a lock there with Android's thread pointer in
  place, and the app crashed (TikTok, as its player started).
- On arm64, a library that patches `sigaction` itself no longer crashes the app, as Facebook's
  crash reporter did at every start: the jump a4l puts there can be copied elsewhere and still
  works.
- An app's launcher entry has `Categories`, from its `android:appCategory` or `android:isGame`, or
  from the kind of app it can be started as (`CATEGORY_APP_*`). One that says nothing is under
  Utilities. Plasma listed them all under Lost & Found. Entries written before get it with the
  next `a4l refresh`.
- One a4l can work with several major versions of FFmpeg: `-Dffmpeg_majors=6,7,8,9` builds for
  these besides the installed one. Before, a system update to a new major left apps without sound
  until a4l was built again. `ACL_FFMPEG` picks one by its libavcodec version.
- `libsoundpool.so` is in `<build>/src/media`, no longer in `<build>/src/audio`.
- After an update of a4l or its runtime the installed apps are compiled again without being asked.
  Their code is tied to the runtime and ART ignores it on another, so apps ran from the JIT until
  someone did this by hand. `a4l refresh`, which the session's broker starts once as it starts,
  does one app after the other at idle priority, and not while the device runs on its battery. It
  also writes launcher entries that are missing, have no icon, or name a program that is gone.
  `ACL_REFRESH=0` leaves it out.
- An app the kernel kills for lack of memory no longer takes the other apps with it:
  `a4l-broker.service` has `OOMPolicy=continue`. Add the line to a unit you wrote yourself.
- A frame that is still being drawn at the screen's tick no longer costs a whole refresh: the next
  one is drawn as soon as it is done. A frame is committed once, not twice.
- `ACL_FRAME_STATS=1` also reports how even motion is on the screen: the steps between frames as
  shown, beside the steps of the frame times the app was given.
- `AccountManager.getAuthToken` by an app signed with another key goes to the authenticator where
  that keeps its tokens itself (`customTokens`), as on Android, for an account the app sees. It was
  refused, and Google Drive could not refresh.
- `Bitmap.createBitmap(Picture)` works. It threw `UnsatisfiedLinkError`, in Apple Music for
  one.
- A finger's moves go to the app once a frame, with the place worked out for the frame, as on
  Android: what follows a finger goes in even steps. `ACL_TOUCH_RESAMPLE=0` turns it off.
- Where a4l draws with OpenGL ES, a window's frame is drawn into the buffer the compositor shows.
  It was drawn into another one and copied, 3 to 4 ms a frame on a PinePhone Pro.
- The icon theme's directory is given a new time with each icon an install writes, so that a desktop
  that keeps what it found looks again.
- An uninstall removes the app's data and cache also where its launch record does not say where they
  are. `PackageManager.getApplicationInfo` throws `NameNotFoundException` for a package that is not
  installed; it made one up.
- The app that keeps an account type is told of every account also for a package that may not see
  them yet, as on Android, unless it is answering that package. "Continue with Google" in LinkedIn
  went on to add an account that was already there.
- An app's `networkSecurityConfig` and `usesCleartextTraffic` are followed, as on Android: a CA the
  app brings is trusted for the hosts it names, and plain HTTP is refused where the app does not
  allow it. Apple Music could not sign in, as its server's certificate was not trusted.
- An app that asks for isolated splits (`android:isolatedSplits`) has each feature split's code in a
  class loader of its own, over that of the split it uses or the base's. Its components and their
  contexts have that loader. All were in one, and Chrome ended as it opened its first screen.
- An app whose launcher Activity is in a feature split gets a desktop entry when it is installed.
  Chrome got none.
- Uninstalling an app forgets what the user said about its permissions, as Android does, and which
  accounts it was let see. It was not asked about again when it returned.
- An app that looks for the accounts of every type no longer starts each app that has one. Google
  Drive started four others as it opened.
- An app that asks for an account to be added while the user is asked whether it may see the
  accounts there are waits for the answer. After a yes it gets one of those. Google Drive showed
  a sign-in page over the account it had just been let see.
- A hardware decoder gets a buffer back when the GPU has read it, and not before. A V4L2 decoder
  does not wait for the GPU itself, and drew later pictures into one still on its way to the
  screen: Spotify's videos flickered on a PinePhone Pro.
- A process that opens another window draws it, where a4l draws with OpenGL ES. Once the app had
  used EGL itself after its first window, the next one was refused the context and a4l ended the
  app: Play services went as it opened its account screen, and the app that had asked was told no.
- The desktop entry of an app in splits has the app's icon. Its picture is often only in the split
  of the device's density, which was not read.
- `Font.getBuffer` gives the font file's bytes. It threw, and with it `Font.Builder(Font)`. Needs
  `libacl_graphics_jni.so` rebuilt.
- A screen started with `FLAG_ACTIVITY_CLEAR_TASK` is made anew when one of its class is on top and
  `singleTop`. The old one got the Intent, and an app that then finished it was left with no screen.
- The video plane shows the decoder of the view that has it, and no other's. In an app that decodes
  for two views at once, or goes on for one that has lost its surface, the pictures of both were
  shown in turn.
- When a screen cannot be started, the log has the causes too. For a layout that could not be
  built it named the view and not what went wrong.
- On arm64 with 48-bit addresses, an app that reads a field of null while the garbage collector runs
  gets its `NullPointerException`, not SIGSEGV. ART's compiler needs the new patch, and compiled
  apps and the boot image have to be compiled again. LinkedIn ended that way.
- A video frame that is due after its window has closed no longer ends the app. It goes to the
  window under the closed one, where there is one. Spotify ended that way while it played.
- An app the broker starts from its launch record has the broker's sound output (`ACL_AUDIO`)
  where the record names none. An app first run before the session had one stayed silent.
- A native thread that draws to a `SurfaceTexture` or an `ImageReader`, and that Java does not know,
  no longer ends the app at its first frame. Spotify's animations did.
- The on-screen keyboard stays up in apps that draw their own text fields and ask for the
  keyboard themselves, as Flutter apps do. It went away at once, or at the next touch.
- The framework's own fragments (`android.app.Fragment`) are started, resumed, paused, stopped and
  destroyed with their Activity, and their loaders run. They were only created: Gmail's setup screen
  listed no account.
- A native library finds its own package's classes as it is loaded, before the app's of the same
  name. The WebView took a class of Gmail's for its own, and Gmail closed as it opened the inbox.
- An app's directory is `/`, as on Android, wherever a4l is started. Nordic's firmware update
  library finds the files of a zip by it, and found none: SRAM AXS could not update a component.
- The `libstdc++.so` native libraries of apps are given is a4l's own. It was the NDK's, which is for
  linking alone and has empty functions: a library that used it crashed at its first `new`, one of
  Prime Video's among them.
- An app's sync adapters run when the app asks (`ContentResolver.requestSync`), and once to set
  up a new account; the settings are kept. The calls did nothing. Periodic syncs are kept and not
  run: they would wake the machine.
- An app can write pictures into its SurfaceView's window with the CPU (`ANativeWindow_lock`), at
  the size and in the format it sets: RGBA_8888, RGBX_8888 or RGB_565. The lock was refused. Prime
  Video's player draws this way.
- A process that draws into another app's video view is told when the view is taken out of its
  window.
- A SurfaceView keeps its surface in a container that lays its views out itself, as Jetpack Compose
  does. The surface went at the view's first resize and did not come back: Prime Video played with
  no picture.
- An app can ask for the shared storage directories before its Application is made. Prime Video did
  not start.
- `getPackageInfo` lists the app's content providers, and `queryContentProviders` finds them. Prime
  Video could not make its device ID and stopped at an error.
- `queryBroadcastReceivers` gives the filter that matched, where it is asked for. A receiver in
  Gmail that hears of new accounts threw without it.
- a4l starts without libcamera, and uses the one the system has: only a module loaded for a camera
  is linked with it. A copy of a4l did not start where libcamera was another version.
- Listeners on a window hear when it gains and loses the focus. Text fields made with a recent
  Jetpack Compose wait for that: the keyboard did not come up in the Play Store's search field.
- Bluetooth: an app can ask to have it turned on (`ACTION_REQUEST_ENABLE`). The desktop's
  dialog asks the user each time. The request was dropped, and the app was only told that
  Bluetooth is off.
- Bluetooth: the first change after an app read the state is broadcast. An app that waited for
  Bluetooth to go on was not told.
- A sign-in in a browser tab that ends at an https address of the app's own (an App Link) returns to
  the app, if the site lists the app. "Sign in with Apple" ended at a page that said "Not Found".
- The on-screen keyboard comes up in an app's text field on Plasma 6.7. The newer text input
  protocol has a request to show it, which a4l did not send.
- A guide to a4l with Google Play on DanctNIX, `docs/danctnix.md`. `tools/android-id.py` prints the
  ID to register the device with, and `tools/wallet-unlock.py` opens the desktop's wallet at login.
- An app hears that it is not kept from the network, after the network's capabilities and link
  properties. A Play Store with a newer WorkManager stopped each download after a second without it.
- Selecting text in a web page no longer ends the app: the toolbar's animated arrow could not be
  inflated ("Can't morph"). Needs `libacl_graphics_jni` built again.
- `ACL_WEBVIEW=builtin` works for an app the broker starts. Its record had the installed WebView
  as the one the app was given.
- `ACL_WEBVIEW_DIAG=1` logs the site and path of each page a WebView shows, without what follows.
- An app shows web pages again where Google's WebView is installed from the Play Store. a4l had
  described that package without its signers, and refused Chromium its own code: "its signers
  changed".
- A Flutter app shows a web page, a map or another Android view among its own picture. What an
  engine draws into an `ImageReader` reaches it, and `Bitmap.wrapHardwareBuffer` works. Needs
  `libacl_graphics_jni` built again.
- An app drawn by an engine of its own no longer ends with EGL_BAD_SURFACE when the engine makes
  its window surface again after another surface, as Flutter does to show a web page.
- A text field in an app that draws with an engine of its own (Flutter) brings up the desktop's
  on-screen keyboard. The app's window had no text input.
- An app uses Google's WebView where the Play Store has installed it and it is newer than the one
  a4l was given. `ACL_WEBVIEW=builtin` keeps to the one given.
- A WebView whose engine is stored uncompressed in its APK, as Google's is, is loaded from there.
  Each app had a copy of its own, 165 MB for Google's.
- The device's own density (`DisplayMetrics.DENSITY_DEVICE_STABLE`) is the screen's. It was always
  160, and the Play Store sent apps their pictures for a screen of that density.
- An app that asks for the WebView's version gets the one of the WebView it has. a4l said 120.0.0.0
  for AOSP's 109.
- The desktop's dialog about a permission is modal for its app: the app gets no touch or key that
  begins while it is up, several questions come one at a time in the order they were asked, and an
  app started from its desktop entry has its window before it, so the dialog is attached to it.
- An app whose first screen an engine draws (Flutter) shows its picture when it is started from its
  desktop entry; its window stayed empty.
- An app that asks for the keystore's ciphers by their provider's name on Android,
  `AndroidKeyStoreBCWorkaround`, gets them; `flutter_secure_storage` failed at every call.
- An app that asks what the device has is told of its location, microphone, sensors and both
  screen orientations. None were reported, though the managers gave them.
- The desktop's Previous button goes back to the start of the track for an app that only skips
  forward, by a seek or the replay button of the app's notification.
- An app that exits takes down the notifications of its foreground Services and its player.
- An app's media session is on the desktop's media controls from when it first plays, not before.
- A notification the desktop refuses for coming too soon after another is sent again.
- An app that asks for every account no longer starts each app that has an account type: one that
  does not run is taken to have the accounts it last showed.
- An ALSA output that has not played yet no longer keeps the speaker running under PulseAudio.
- `docs/pinephone-pro.md` lists every setting changed on the phone, why, and how to undo it.
- `SoundPool` gives the sound device nothing while no sound plays. It sent silence for as long as an
  app kept a pool, which held the device open.
- `getSystemService` gives a `MediaProjectionManager`, and the screen capture it asks for is
  declined. Google Meet's "Share screen" crashed the app.
- A notification below high importance goes to the desktop with low urgency, as Android lists one
  without showing it over the screen. A foreground service's or a sync's popped up like a message.
  `ACL_NOTIFY_QUIET_ENTRY` sends them under a desktop entry of their own, for Plasma Mobile.
- An app finds its own task in `ActivityManager.getAppTasks`, with the ID `getTaskId` gives.
  Google Meet watches its call's task there and hung up a second after joining.
- Java's OpenGL ES 3 calls reach a context that is bound for native GL, as the ES 2 ones did.
  Google Meet's fences were never made there. Needs `libacl_gles_jni` built again.
- `EGL15` and `EGLExt` work, and a `SyncFence` waits for its fence. Google Meet encodes its
  video with them.
- A provider's context is the app's Application, an app finds the exported providers of the other
  installed packages, and another app's install time is no longer 0. Google Keep fetched no notes.
- The on-screen keyboard no longer counts as a configuration change where the desktop makes the
  window lower for it. Google Meet hides the keyboard on one, and lost it as soon as it was up.
- An app that draws with EGL14 on a TextureView gets its surface (Google Meet's videos).
- `CamcorderProfile` answers with the video sizes of the host's cameras. CameraX reads it when it
  starts, and did not start.
- An app reads back the audio mode it set, and its listeners hear of it.
- The on-screen keyboard is told what a text field takes: a number pad for a phone number, no
  completion for a password. An app may change it with the keyboard up (the keypad button of
  Google Meet).
- An app that shows and hides the keyboard while it is busy gets its full window back on KDE's
  Plasma Mobile: the hide waits until the window has the size asked for.
- Apps get a StatusBarManager; one that offers its Quick Settings tile is told there is no status
  bar. Google Keep asks for it before its first screen, and did not start.
- Apps get a BlobStoreManager, with an empty store. Google Messages lists its leases when it starts,
  and failed on every try.
- Apps are told of a built-in speaker and a built-in microphone (AudioManager.getDevices), and of
  the speaker as the device for calls. The lists were empty: Google Meet threw on each tap that
  starts or schedules a call, and nothing happened.
- An app that is not signed as Play services is (Google Meet) can see the user's Google account:
  the user is asked once, when the app looks for one, and the answer is kept for the app.
- Sound through ALSA no longer cuts out where the sound server holds more than a4l gave it (Pandora
  on a PinePhone Pro, whose PulseAudio holds 116 to 156 ms): running dry in a sound makes the
  silence put before the next one longer, up to 200 ms.
- a4l's own network, Wi-Fi and Bluetooth classes have the public methods and types they lacked
  (about 300). Pandora ended on two of them as it started. What a4l does not do for an app, such as
  a Bluetooth socket or a Wi-Fi network of the app's own, is refused as Android refuses it.
- PackageManager gives an app's icon, its own or another installed app's, and the system's icon for
  one that has none; it gave null. Play services measures the icon of the app that asks for a
  sign-in, and Dropbox's sign-in ended there. Another app's label and resources are read too.
- An app whose canvas fills a fullscreen window (SketchBook) shows its menus and can be left on a
  compositor that stops answering the window's frame callback: the views are paced by the canvas's
  plane. Work posted to the main thread no longer waits for a frame that does not come.
- A canvas is given its surface after the views are laid out to a new window size, not at the old
  size first. SketchBook used a whole core after its window went fullscreen.
- A native library is set up once, however often an app loads it. Discord aborted as it started.
- `TrafficStats` has the per-protocol and per-interface calls. Google Drive did not start without.
- An app opened in the second it was ending itself for being unused in the background stays, and
  shows its window. Google Meet stayed on its splash screen.
- `startIntentSenderForResult` with another app's `PendingIntent` returns its result. An app that
  looks for a saved Google sign-in, as Dropbox does, took no taps after it.
- An app can ask EGL for a recordable config (`EGL_RECORDABLE_ANDROID`) or one the display can show
  (`EGL_FRAMEBUFFER_TARGET_ANDROID`). Mesa refused the whole request, and a drawing app had no
  canvas.
- Two apps in the background that had once talked to each other kept each other running for good.
  One now ends when no call has crossed between them for a minute, unless another app has one of
  its Services bound, it has a Service in the foreground, or it has a window, a job or an install.
- `ACL_BACKGROUND_KEEP=1` in an app's environment keeps it running in the background, for one that
  others count on, such as Play services, which holds the connection push messages come over.
- An app started in the background ends when its next job is more than an hour away, also one
  that failed and is to be tried again. A job days ahead had kept it running for good.
- An app passes over a message of the app broker's that it does not know. It had hung up, and the
  broker started another process beside it for each app that asked.
- `MediaPlayer` plays the sound of a file or of an app's `MediaDataSource`, with seeking and
  looping. It does not show a video's picture, play an address, or change the speed.
- `MediaRecorder` records sound: AAC in MP4, 3GPP and ADTS files, and Opus in Ogg and WebM where
  FFmpeg has libopus. AMR and HE-AAC are written as AAC. It does not record video.
- A `singleInstance` screen started with `FLAG_ACTIVITY_CLEAR_TASK` no longer closes the app's other
  screens, which are in another task on Android. Conversations' window was black after a call.
- A closed camera is let go while its last picture is still shown. The picture kept every camera
  device open, and a PinePhone Pro's lens motor powered, until the app ended.
- A window with several SurfaceViews drawn into with GL shows them all, as a video call needs: one
  is on the plane and the rest are drawn among the app's views. Only the first had a surface.
- An app on the View-tree present can set its GL up on EGL14's default display before it has a view,
  and `eglTerminate` on that display no longer ends the other contexts on it.
- A camera2 preview into a SurfaceTexture has the size the app set with `setDefaultBufferSize`.
- A recording that an app's native thread starts, as WebRTC does for a call, no longer hangs with
  ACL_AUDIO=alsa on a PulseAudio host. The microphone is opened on a thread of a4l's own.
- Apps that place calls with WebRTC get past setup: a GL config asked for without a surface type is
  found, and `android.media.audiofx` says the host has no effects instead of failing to load.
- `PackageManager.hasSystemFeature` answers for the host's cameras, so an app shows its camera and
  video call buttons. libcamera runs only while an app has a camera open: before, asking which
  cameras there are kept their devices open, and a PinePhone Pro's lens motor powered, until the app
  ended.
- A camera preview keeps to the frame rates its app asked for on a Rockchip ISP. In a dark room a
  PinePhone Pro's rear camera came down to one frame a second.
- Apps find and use the host's cameras through `android.hardware.camera2`: a preview,
  `YUV_420_888` images, JPEG photos and focus. The cameras are of the LEGACY hardware level.
- An `ImageReader` of `JPEG` or `YUV_420_888` can be given images whose bytes the app reads.
- Drawn with OpenGL ES, a TextureView's video and camera frames are imported by the GPU. Each was
  read back and copied before.
- `android.hardware.Camera` focuses a camera whose lens libcamera does not move, as a PinePhone
  Pro's rear one: `autoFocus`, the `auto`, `infinity` and `continuous-*` focus modes, and
  `AutoFocusMoveCallback`. It goes by the middle of the preview; there are no focus areas.
- A build is optimized unless told otherwise (`buildtype=debugoptimized`). It was not, by Meson's
  default. A build directory made before keeps its setting: `meson configure build
  --buildtype=debugoptimized`.
- `Camera.takePicture` gives an app a JPEG of the picture size it set, with the rotation, date and
  size in Exif. A camera that gives no picture is reported to the app's ErrorCallback.
- The screen follows the brightness an app's window asks for (`screenBrightness`), and is at least
  60 % bright while a camera's preview runs. The level from before is put back after, unless it was
  changed meanwhile. A brightness above 0 no longer rounds to a backlight's 0, which may be off.
- `android.hardware.Camera` shows a live picture, from libcamera: on a SurfaceView, a TextureView or
  a SurfaceTexture of the app's own GL, turned by `setDisplayOrientation` and mirrored for a front
  camera, with the bytes to a PreviewCallback as NV21 or YV12. `startPreview` threw before. camera2
  still lists no camera.
- a4l builds with libcamera 0.8, which renamed the values of its Location property.
- A camera's `CameraInfo.orientation` is clockwise, as Android has it. It was libcamera's angle,
  which is counterclockwise: 90 and 270 were exchanged.
- A sound output with nothing to play for 2 s is stopped, and started again by the next sound. A
  paused track left the ALSA or PipeWire stream running, so the sound server could not suspend
  the device.
- `docs/pinephone-pro.md` has the CPU settings that make scrolling smoother on a PinePhone Pro.
- The screen stays on while an app asks for it, with `FLAG_KEEP_SCREEN_ON` on a window or
  `keepScreenOn` on a view, as video players do. The desktop is asked through Wayland's
  idle-inhibit protocol, and only while the window is on the screen. The request was dropped,
  and the screen went dark during a video.
- A thread that logs while the process exits no longer aborts it. The log's sink was destroyed
  first ("pure virtual method called").
- VP8 and VP9 are decoded where GStreamer does it, in hardware on an RK3399. One of its
  decoders for video with an alpha channel was taken, which does not decode the usual kind;
  a YouTube page in Firefox on a PinePhone Pro stayed black until it tried H.264.
- Sound through ALSA no longer crackles where the device takes it in large blocks, as
  PulseAudio does. The device is given 50 ms of silence before a sound that starts, and keeps
  that much queued; the delay is in the timestamps a player reads.
- A web link sent to an app by name goes to the app's Activity that takes web links:
  `a4l open org.mozilla.firefox --view=https://...` opens the page. It opened the app and
  dropped the link.
- A desktop notification does not need the notification daemon to be there when the program
  starts. It was looked for once, so a broker started at login, before the shell, told of no
  text message until it was started again. What comes before the daemon is told when it comes.
- `getSystemService` finds `DevicePolicyManager` and `DownloadManager` by class. They were
  there by name only, and the thread with which Google Messages connects to Play services
  ended.
- Apps get Android's text classification service, with no classifier installed. It was
  missing, and Google Messages ended when a conversation was opened.
- An app with native code is no longer woken ten times a second by a4l's own check that its
  fault handlers are in place. An app's handler for `SIGSEGV` or `SIGBUS` is turned away as
  it is installed, and the check ends a minute after start.
- A job with trigger content URIs waits for the content to change and is told what did. It
  was run at once, and as such a job schedules itself again to wait for the next change, it
  ran without end: Google Messages kept a processor core busy in the background.
- A signal handler an app's library installs runs as Android code wherever the signal finds
  the thread. One that came while the thread was in Java, or in a call the library had made
  into a4l, found the host's thread data in place of its own and ended the app with SIGSEGV
  on arm64; on x86-64 it read another thread's. Candy Crush Saga, which signals its own
  threads, died of it within a minute of starting.
- An app is not woken by Bluetooth it has no use for. Each a4l process was sent every signal
  of the Bluetooth daemon, whether or not its app used Bluetooth: while any program on the
  machine scanned, one for each advertisement heard. A process now hears of the adapter, of
  paired devices and of those it connects to, and of all devices only while it scans,
  advertises or serves. A device paired from the desktop meanwhile is found when the app
  next asks for its paired devices. The check that ends an idle background app no longer
  wakes it every second (#686).
- `android.net.LocalSocket` and `LocalServerSocket` work: data, descriptors, and the peer's
  credentials. Their native methods were missing, and a thread that used one ended with
  `UnsatisfiedLinkError` (#683). A name in Android's abstract namespace is a socket file in
  `$XDG_RUNTIME_DIR/a4l/local`, the user's alone, and not a name every user of the host can
  connect to; an app's native code that uses abstract addresses itself does not meet it. A
  peer that is not the app's own process has the uid of nobody.
- The launcher entry an install writes names the `a4l` on `PATH` where that is the program
  that runs, so an update that moves the program and keeps the link leaves the entry
  working. It runs `a4l open --notify`, which tells the user in a desktop notification
  when the app cannot be started; the launch splash was all there was to see (#684).
  Entries that are there already are written again by the app's next install.
- The broker does not leave when idle while it has text messages to keep: a modem is
  there and an app has the SMS role. Its systemd user unit can be enabled, which starts
  it with the session: `systemctl --user enable --now a4l-broker.service`. Started on
  demand only, it heard no message that came before the first app (#695). It asks once
  each time it goes idle and then waits with no timer.
- A package installed and never run is started with the installer's runtime and session
  settings and nothing else of its environment. It had all of it: a fullscreen setting, a
  trace, and `ACL_ALLOW_DEVICES`, by which a permission given to the installer by hand
  went to every app it installed. Its sound output is the broker's where the broker's
  environment names one (#687).
- Bluetooth: the links an app made are dropped when its process ends, at the end of a
  run, on SIGTERM or SIGINT, and when the app exits itself. BlueZ keeps a link after the
  program that asked for it has gone, and a peripheral that takes one central stopped
  advertising: the app's next run did not find it. A device that was connected before
  the app asked is left. Not after SIGKILL or a crash.
- A swipe up from the bottom edge is the home action, as on Android: the app steps aside
  as below, whatever it does with Back, and its launcher entry brings it back. A game
  that takes Back itself and does nothing with it at its first screen could not be left
  (#693). On for an app registered with the broker; off with `ACL_BACK_GESTURE=0`.
- An app that moves itself to the back (`Activity.moveTaskToBack`) steps aside: its
  Activities are paused and stopped, the surface it draws to goes, its window is taken
  off the screen, and it runs on. Its launcher entry (`a4l open`) brings it back,
  restarted and resumed. Only for an app registered with the broker, and on xdg-shell;
  elsewhere the call is answered false.
- Each text message the broker keeps for the default SMS app is told to the user with a
  desktop notification of its own, "Message from (555) 555-0123". It has the sender and
  not the text. A click on it opens the app with the SMS role at the conversation with
  that sender; nothing else opens the app, and a4l does not take a notification away
  (#695).
- The broker keeps the SMS that come while the default SMS app does not run, and the app
  is given each once when it starts. A message was heard only by an app that ran, and
  where another program takes messages from ModemManager it was lost to the app (#695).
  The broker reads a message only while an app has the SMS role, and only while it runs
  itself: one started on demand that leaves when idle does not listen afterwards.
- The app with the SMS role has the SIM's ICCID in its subscription, as Android's default
  SMS app has; every other app is given "" as before. The question for the role says so
  (#691).
- A SIM that is ready is `SIM_STATE_LOADED` to `getSimApplicationState`, there is a
  carrier config service (`CarrierConfigManager`, Android's defaults), and
  `SubscriptionManager.getPhoneNumber` gives "" and not null. Google Messages took the
  SIM as absent without the first two and stopped on the third (#691).
- Android's SMS store: `content://sms` and `content://mms-sms`, which a text message app
  lists and, as the default SMS app, writes. Only the app with the SMS role writes;
  another app with READ_SMS reads. When it starts, that app is given the received
  messages the modem holds from before, each once, as `SMS_DELIVER`. One SQLite file for
  the user's apps, `$XDG_DATA_HOME/a4l/telephony/mmssms.db`.
  There is no MMS. There was no store, so the default SMS app listed nothing (#691).
- The SMS role (`RoleManager.ROLE_SMS`). A text message app asks for the role with
  `createRequestRoleIntent`, the user is asked once ("be your text message app"), and the
  role brings the SMS and phone-state permissions, as on Android. Its holder is given
  `SMS_DELIVER`. There was no role, so such an app was never asked and never allowed
  (#691).
- Back is given to the app as a key before a4l acts on it, as on Android: an Activity that
  takes the key in `onKeyDown` keeps it and is not finished, which is how a game asks
  "quit?" or closes its menu. A swipe from the edge destroyed a game's Activity instead.
  An Activity's own `onBackPressed` is called as well, and one that ends in the
  framework's is finished. An app with `android:enableOnBackInvokedCallback` gets its
  back callback and no key, as from Android 13; those callbacks were dropped (#686).
- Another installed app's `ApplicationInfo.metaData` is what its manifest declares. It was
  empty, and Play services, which reads a game's Play Games id there, reported every game
  as misconfigured and refused its sign-in (#690).
- Touch mode is on at the start, off after a key that moves the focus or types, and on
  again at a touch, and each window is told of the change, as on Android. It was never on:
  every app took itself to be worked with keys.
- A Dialog shown again after a dismiss has its views attached to a window again. a4l
  attached a dialog's views the first time only, and the dismiss detaches them: the dialog
  was drawn and took touches, but a WebView in it took itself for off screen. The agreement
  page of Candy Crush Saga heard the tap on Accept and never answered.
- A list a system service would send and a4l has no answer for is empty, not null:
  `ActivityManager.getRecentTasks` ended on a null object, in the Play Store each time it
  followed a link.
- A text field that turned the keyboard off for itself
  (`TextView.setShowSoftInputOnFocus(false)`) brings none: the display of Calculator, which
  has its own keys, brought the keyboard up on each touch.
- The keyboard follows a focus that moves with no touch, and a request made through the
  window's insets controller (`WindowInsetsController.show(ime())`, as Compose asks): a4l
  looks again at whether the focused view takes text. It looked only after a touch, so the
  Play Store's search page, whose field takes the focus by itself, got no keyboard.
- `a4l open <package> --view=<link>` has the app open a link, as a browser hands one to the
  app that claims it: the Play Store on an app's page with `market://details?id=`. The
  Activity of the app that takes the link is started with it, in an app that runs or one
  the broker starts. The broker protocol is version 11.
- An app's own request for the keyboard is taken: `InputMethodManager.showSoftInput`,
  `hideSoftInputFromWindow` and `restartInput` act on the focused view. No view was ever the
  served one, so each call was dropped, and a page that gives its field the focus after the
  tap that opened it (the Play Store's search) got no keyboard. An app also gets one
  `InputMethodManager`, not a new one for each request.
- `Binder.isDirectlyHandlingTransaction` and `getCallingUidOrThrow` work: true and the caller's
  uid on a thread answering a call from another process, also with the calling identity
  cleared. The method was missing, so the games module of Play services ended its Binder
  thread on the first call from a game, which then got no answer.
- A database named by a full path gets its directory made, as on Android. The Play Store keeps
  one in a directory of its cache that nothing else creates, and could not open it.
- `StorageManager.getUuidForPath` and `getAllocatableBytes` answer for an app's directories:
  the default volume and the free space there. The first ended on a null array, and a Play
  Store that asks before it copies a download into an install session then left a broken
  file in the session, which failed the install.
- An app's jobs run. `JobScheduler.schedule` answered success and dropped the job; now the
  app's `JobService` is bound in its own process when the job is due, and `jobFinished`,
  `onStopJob`, `cancel`, enqueued work, periodic jobs and the backoff of a job that asks to
  run again are honoured. Constraints (network, charging, idle) count as met, and a job due
  after the app has ended does not run. A `--background` app with a job waiting is not idle.
- Install sessions are real. `PackageInstaller.createSession` gave session 0 and
  `openSession` nothing, where an app store stopped before any download. A session now has
  an id, takes the files written to it, reports its details and progress, outlives the
  process, and on commit is checked (APK signatures, one package, version and signer, no
  other signer or lower version than the one installed) and put in
  `$XDG_DATA_HOME/a4l/packages/<package>/<version code>/` (`ACL_PACKAGES_DIR` names another
  directory); the installer gets Android's status for the result.
- A package in that directory is installed to every app that runs with the broker: the
  broker answers `getPackageInfo` from its newest version and gives it a uid before its
  first run, and lists it for `getInstalledPackages` and `getInstalledApplications`, which
  were empty. `getInstallSourceInfo` and `getInstallerPackageName` name the app that
  installed it, `getPackageUid` is answered, and the installing app's receivers get
  `ACTION_PACKAGE_ADDED` and `ACTION_PACKAGE_REPLACED`. `a4l broker --packages=<dir>` names
  the directory.
- An installed package can be started by another app: `getLaunchIntentForPackage` answers
  for it, from its APK, and the broker starts a package that has never run from the package
  directory, with the splits beside it, as the app that asks was started (its `a4l run`
  options and environment). A package that has run is started from its newest installed
  version, not the APK it last ran from. The Play Store's "Open" takes this path.
- Uninstall: `PackageInstaller.uninstall`, and the hidden `PackageManager.deletePackage`
  the Play Store uses, remove a package from the package directory, for the app that
  installed it; another app is refused (`STATUS_FAILURE_BLOCKED`). As on
  Android the package's processes are killed and its data and cache deleted with it, and
  its launch record. The installing app's receivers get `ACTION_PACKAGE_REMOVED` and
  `ACTION_PACKAGE_FULLY_REMOVED`. It needs the broker, which does the removing; both calls
  did nothing before, and the Play Store's page stayed on "Uninstalling".
- Install sessions: a session callback is told of a session another of the app's processes
  made, changed or finished, with the processes apart (`ACL_PROCESSES=split`); only the
  process that installed was told, and the Play Store's page, drawn by another, kept a
  dead "Cancel" after its install. `RollbackManager` answers that there are no rollbacks
  and `PackageManager.getArtManager` that profiling is off; both threw, the first where
  the Play Store loads the page of an installed app.
- Settings report a device past its setup wizard: `Settings.Global.DEVICE_PROVISIONED` and
  `Settings.Secure.USER_SETUP_COMPLETE` read 1, where both were unset. The Play Store holds
  every install back while they read 0.
- Four apps for checks on a device with a modem, by hand: a GPS walk test, a call test, a
  text test and a modem readout (`tests/fixtures/device_*`, built by
  `tools/build-fixture-apk.py`; `docs/device-checks.md` says what to look for).
- arm64: ART's libraries use the runtime's zlib, not the system's: a4l loads the staged
  `libz-host.so` in front of it. They called zlib by bare names and got the distribution's,
  which on a phone was plain zlib. The carried zlib patch also has the library look at the
  processor as it loads, so `CRC32` and `Adler32` are fast in an app that has compressed
  nothing. `ACL_ZLIB=runtime|system` chooses; x86_64 keeps the system's. The runtime has to
  be staged again.
- Location: with GeoClue2 as the source and the receiver in a modem (a phone), an app's
  GNSS status has the satellites and its NMEA listener the sentences; both were empty.
  a4l reads them from ModemManager, where GeoClue2 gets the position. A satellite fix's
  accuracy is no longer GeoClue2's 0, 1 or 3 m: it is the receiver's horizontal dilution
  times 5 m where that is larger.
- The app's density follows the window's scale while it runs: a window moved to an output
  of another scale, or an output whose scale is changed, gives the app a configuration
  change with the new density (#397). Views built before the change keep their pixel sizes;
  `ACL_DENSITY_DPI` still sets the density over the output's.
- Telephony: an app's signal level (the bars) is the modem's percentage by quarters, as the
  desktop's indicator shows it; 39% and up was four bars. `TelephonyManager.isDataEnabled`
  is answered from the modem's data connection; since Android 12 it asks in a form a4l did
  not answer, so it was always false.
- Telephony: an app answers the call that rings (`TelecomManager.acceptRingingCall`, with
  the permission that making calls takes). The call is kept as one the app made is: a
  notification with a button to hang up, and it ends when the app does. A call that
  ModemManager does not allow the session is said to be that, not only "not made".
- A window an app draws with its own EGL surface (a game) keeps up with a resize that
  comes after its first frame: the compositor is told the surface's new size. It was told
  only before the first frame, so a game made fullscreen later, or one whose window was
  resized at a scale other than 1, had its frames scaled into the old size.
- An app that hides the system bars (a game, a video played full screen) gets a fullscreen
  window where its window already fills the screen, as on a phone's shell, and its window
  back when it shows the bars again. A floating or tiled window on a desktop is left as it
  is; `ACL_FULLSCREEN=app` makes it fullscreen there too, and `ACL_FULLSCREEN=off` turns
  this off.
- An app that asks for landscape is shown in landscape on an upright screen: a4l reads
  `android:screenOrientation` and `setRequestedOrientation()`, presents the window's
  picture turned and tells the app the landscape size. Only a window that is upright and
  maximized or fullscreen is turned, so a desktop window keeps its shape.
  `ACL_ROTATION=off` turns it off. Not turned yet: the video plane, and under `--split`.
- An app that asks for landscape on either side (`sensorLandscape`, `userLandscape`) is
  shown on the side the device is held: a4l follows the accelerometer.
- The accelerometer reads in Android's axes and sign: the IIO reading is turned by the
  device's mount matrix and negated. A device lying screen up read -g on z.
- A GL view under an app's views keeps its window when the app makes another GL window:
  a second map on a `SurfaceTexture` took the first map's window and ended the app.
- An app finds another installed app's services. `queryIntentServices` and `resolveService`
  answered only for the app's own, so a library that looks a service up before binding
  found none: Play Billing reported billing unavailable, and Candy Crush Saga waited at its
  first screen. The exported, enabled services of the other package's manifest answer now.
- The main thread has its NDK `ALooper` before an Activity's `onCreate`. It was made when the
  frame loop started, which is later; `GameActivity` asks in `onCreate` and ended on a null
  one, as did a `NativeActivity` library that asked in `ANativeActivity_onCreate`.
- A bind to an app that cannot start no longer leaves the caller waiting. The broker took a
  package with a launch record as startable though its APK was gone, `bindService` said yes,
  and nothing told the connection that the start had failed: the Play Store waited a minute
  in "Pending" on its verifier before each install. Such a package is not installed now, so
  the bind is refused at once, and a connection whose target fails to start gets
  `onBindingDied`.
- Two build options, both `auto` by default so a default build does not change. `-Dmodem`
  is ModemManager behind `TelephonyManager`, calls and SMS; it needs sdbus-c++ and follows
  it. `-Dlocation` is the location sources: GeoClue2, gpsd, NMEA and replay. Disabled, the
  code is left out and the app gets the answer of a host without the daemon: no SIM and no
  service, and no location provider unless `ACL_LOCATION_LATLON` sets a position by hand.
- A window no longer stops drawing until it is touched. A driver's swapchain reads the
  Wayland connection from a thread of its own; a frame callback it read for the window's
  queue woke no one, and the frame loop waited for it until some other event came. The Play
  Store stayed white on the PinePhone Pro. While a frame callback is outstanding the loop
  now looks again each tick, less often when nothing comes (#652).
- An app installed through an install session is compiled ahead of time. The session ran
  no compiler, and the profile a store hands over for it (`base.dm`) was stored and ignored,
  so the app started from the JIT. After the commit, `a4l dexopt` (new) compiles the base
  APK with that profile, or with the APK's own, to `oat/` beside it, in a process of its own
  at low priority; Install does not wait for it. It needs `dex2oat64` and a boot image in
  the runtime. `ACL_INSTALL_AOT=0` leaves it out (#655).
- A staged arm64 runtime has `dex2oat64`: the tree's static `dex2oats` for linux_bionic
  arm64, which runs beside glibc. An arm64 runtime had no compiler, so nothing installed
  there was compiled (#655).
- `a4l run <package>` starts an app installed in the package directory by its package
  name, with the splits installed beside it. An installed app could be opened only from
  the app that installed it (#656).
- An app installed through an install session gets a desktop entry, as it gets a launcher
  icon on Android: `<package>.desktop` and its icon in the data home, where the app has an
  Activity a launcher starts and the installer runs under the broker. The entry runs
  `a4l open <package>` (new), which asks the broker to show the app: one that does not run
  is started as the broker starts it for another app, with what its installer was run
  with if it has never run, and one that runs with no screen open starts its launcher
  Activity. An uninstall removes the entry. `ACL_INSTALL_DESKTOP=0` leaves it out, and
  `ACL_DESKTOP_DATA_HOME` names the data home where `XDG_DATA_HOME` is the app's own. The
  broker's protocol is version 7 (#656).
- `-Ddesktop_entry` is a build option, `auto` (enabled) by default. Disabled, for a system
  whose shell reads no desktop entries, an install session writes neither the entry nor the
  icon; `a4l open` is there either way.
- Install sessions, after a review:
  - One version of a package is installed. An update went in beside the version before it,
    which stayed for good with its compiled code; the compile and the desktop entry took
    whichever of the two the directory listed last. The versions before go when the new one
    is in place, and a downgrade that is asked for leaves the lower version, where it
    reported success and the broker went on with the higher.
  - Two commits at once in one process are both installed. The second failed on the
    directory's file lock, which is the process's, and released the first one's.
  - An update signed by one more signer than the installed version is refused; only the
    first signer was compared. An update signed by a key the installed one rotated to (APK
    Signature Scheme v3) is taken; it was refused.
  - `createSession` refuses an installer name that is not the caller's, as Android does.
  - A same-version replace that stopped between its two renames is put back by the next
    install.
- A periodic job no longer runs when it is scheduled, which for an app that schedules its
  jobs at each start was every start: it runs in the last flex of its period, and not in the
  first minute. A background app is kept from ending by a job that runs or is due within
  five minutes, not by any job that waits: with a periodic job it never ended.
- A package that has never run is started with the runtime and APK checking of the app it is
  started as, and none of that app's other options: with the installer's `--signer` it
  refused to run, and its `--ivi-surface-id` was taken.
- An uninstall does not hold up the broker while a large app's files are deleted: the package
  and its data are renamed out of sight, the answer is sent, and a child deletes them.
- `SECURITY.md` says who can install and uninstall: any app, as the app it says it is.
- A package that is updated while it runs is stopped, as Android stops it, and its main
  process started again from the version installed: an update removes the version before
  it, and the app went on with only the files it had open. The installer tells the broker
  when its install ends (protocol version 8). This holds for an installer that updates
  itself, and for Play services updated under the apps that use it, which the Play Store
  does with both: the update is taken, and the package runs it from then on. No screen is
  opened for the package started again.
- A job that waits to run once keeps a background app from ending whenever it is due; only
  a periodic job due more than five minutes off does not. An install that backed off for
  longer was dropped with the app.
- What an uninstall that was cut short left set aside in the data and cache homes is
  deleted by the next uninstall.
- Back on a touchscreen: one finger swiped in from the left or right edge of the window
  is the back action, as in Android's gesture navigation. Back was the Escape key only,
  so on a phone a window with no back arrow of its own could not be left. A tap at an
  edge, a scroll along it and a second finger are the app's as before; a mouse is never
  taken. `ACL_BACK_GESTURE=0` turns it off. Not yet for an app that draws its window
  through GL itself.
- A thread dump (`kill -QUIT`) of an app with native threads comes at once and no longer
  ends the app (#653). ART's dumper signals each thread to read its stack. Its handler ran
  under bionic's thread pointer on a thread in the app's native code, which on arm64 ended
  the process; it now runs through a4l's signal shim. The dumper also waited five seconds
  on every thread that keeps the signal blocked (a GPU driver's workers, GLib's): over a
  minute for one dump. Those threads are now reported as unreadable without the wait.
- Other running apps are told when a package is installed, updated or removed: the broker
  sends each registered process `PackageChanged` (protocol version 10), and the app drops
  what it kept of the package and gives its receivers `PACKAGE_ADDED`, `PACKAGE_REPLACED`,
  `PACKAGE_REMOVED` and `PACKAGE_FULLY_REMOVED`. Before, only the installer's own
  processes heard, and another app kept a stale record of the package (#656).
- The app broker is started when it is needed and leaves when it is not:
  - `a4l open`, and `a4l run` with `ACL_BROKER=1`, start a broker on the default socket
    when none runs there, so a desktop entry an install wrote works with nothing started by
    hand. `ACL_BROKER_START=0` leaves it; `ACL_BROKER_LOG=<file>` keeps its log.
  - `a4l broker --idle-exit=<seconds>` leaves when no app has been connected for that long.
  - `a4l-broker.socket` and `a4l-broker.service`, systemd user units (`-Dsystemd_units`):
    systemd listens on the default socket and starts the broker for the first app. The
    broker serves a listening socket passed to it (`LISTEN_FDS`).
  - One broker serves a socket however each was started: it holds a lock beside the socket.
    Two started at once could both take the socket file, the second from under the first.
  - The broker on the default socket has the bus name `io.github.android_4_linux.a4l.Broker`
    on the session bus, and a D-Bus service file (`-Dbus_activation`) lets the bus start it.
    `a4l open` asks the bus first and starts a broker itself where the bus has none. The
    name takes no calls. Where the systemd units are installed too, the service file names
    `a4l-broker.service`, so both lead to one broker.
  - A broker started outside the session takes the display and the session's bus from the
    `a4l open` that asks it (protocol version 9), for the apps it starts.
- An app is asked about before it installs or uninstalls: a dialog, "Allow <app> to install
  and remove apps?", whose answer the permission store keeps for the app (`install-apps`;
  `ACL_ALLOW_DEVICES=install-apps` where there is no store). Without a yes the session ends
  with `STATUS_FAILURE_ABORTED`. The Play Store and Play services are not asked. Any app
  could install and uninstall without a word.

## 0.1.0 - 2026-12-01

The first release. a4l runs an unmodified Android app as a native Wayland client: its DEX on
real ART, in one glibc process with a4l's native core and the app's own NDK libraries, on the
compositor the system already runs. No emulator, no Android image, no binder.

Built from 364 merged pull requests since 2026-07-09. The test suite is 135 tests.

### Hosts

- x86-64, on a desktop.
- arm64, with the glibc host ART from `tools/aosp/glibc-arm64`: Raspberry Pi 4 and 5.

### Compositors

Run on each of these:

- Mutter (GNOME), on an x86-64 desktop.
- Weston: its desktop and kiosk shells, headless, and ivi-shell with `--ivi-surface-id`.
- The wlroots family: sway and tinywl on x86-64, and cage on a Raspberry Pi 5.

### What runs

The README's table is the record, with the date each was seen. In short: Sonos, Pandora,
Spotify and its Android Automotive build, WhatsApp, Telegram, Microsoft Teams, Waze, Zwift,
Trailforks and SuperTuxKart 1.5 run; of 18 F-Droid apps run headless, 17 reach layout.

### What an app gets

- **Drawing.** Compose and Views through Skia (Ganesh Vulkan) into a dma-buf with no copy.
  Flutter on an unmodified engine. Chromium WebView. Video in a `SurfaceView` on a subsurface.
  Native GL (`GLSurfaceView`, SDL2, Unity, libGDX) through Mesa, and a GL view under an app's
  other views.
- **Native code.** The app's bionic libraries load in process through AOSP's linker, against
  a4l's own `libandroid.so`, EGL, GLES, OpenSL ES, AAudio and media NDK.
- **The desktop.** Notifications, media controls (MPRIS), links and sign-in pages, the
  clipboard, the keyring, the host's time zone, locale and color scheme.
- **Devices.** Audio through PipeWire or ALSA, hardware video decode (V4L2, VA-API), cameras
  through libcamera, location through GeoClue or gpsd, networking, Bluetooth through BlueZ.
- **Packages.** APKs and app bundles (`.apkm`, `.apks`, `.xapk`), signature checks (v2, v3,
  v3.1), a boot image for the framework, and an app's code compiled with its baseline profile.

### Not in this release

- Google Play services and the Play Store. An app that needs them stops where it asks.
- More than one app at a time, with Binder between them.
- Confinement of an app's native code. APK signatures are checked, and required only with
  `--verify=require` or `--signer`. See `SECURITY.md`.
- An on-screen keyboard. Typing needs a keyboard.
- Sign-in through Google or Facebook has not been tested; QR code and email sign-in work.

### Known limits

- A real app needs `ACL_PRESENT_GPU=1`; the default `wl_shm` path shows only a4l's own bitmap.
- The app's density is read once at start and does not follow a window moved to an output with
  another scale (#397). `ACL_DENSITY_DPI` sets it.
- A plain `SurfaceView` is taken for a video view. An app that draws GL into one (a Mapbox
  map) needs `ACL_SURFACEVIEW=plane`.
- An app laid out for a phone looks wrong in a window that is not phone shaped. Size the
  window, or the output, to the shape the app expects.
- An app that checks its own integrity will usually refuse to start.

### Building

Meson, C++23. Needs a host ART build from an AOSP tree at the tag in
`third_party/aosp/METADATA` (android-13.0.0_r84); the README's quick start has the steps.
