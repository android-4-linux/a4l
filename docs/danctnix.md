<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Provenance: original a4l documentation, from a setup done on a PinePhone Pro; DanctNIX's release notes and Tow-Boot's device page for the image and the boot keys. No GPL-3.0 sources. -->

# Getting started on DanctNIX (Arch Linux ARM) with Google Play

Done on a PinePhone Pro on 2026-12-31 with DanctNIX 20260630: Plasma Mobile 6.7.1, kernel 6.18.37,
Mesa 26.1.3, PipeWire 1.6.7. At the end the Play Store installed an app, and its login was still
there after a restart. The paths below are simpler than the ones used, and the services were started
with `systemd-run`; the settings are the same.

a4l has no package for phones yet. You need a PC with the AOSP tree a4l is built from.

| Step | Where |
|---|---|
| [1. Install DanctNIX](#1-install-danctnix) | PC, phone |
| [2. Put a4l on the phone](#2-put-a4l-on-the-phone) | PC, phone |
| [3. Make a wallet](#3-make-a-wallet) | Phone |
| [4. Play services and the Play Store](#4-play-services-and-the-play-store) | Phone |
| [5. Register the device](#5-register-the-device) | Phone, browser |
| [6. Start a4l at login](#6-start-a4l-at-login) | Phone |
| [7. Google's WebView](#7-googles-webview) | Phone |
| [Not tried yet](#not-tried-yet) | |

## 1. Install DanctNIX

Release [20260630](https://codeberg.org/DanctNIX/Pine64-Arch/releases/tag/20260630) is the one
with Plasma Mobile for the PinePhone Pro; 20260904 has none. Check the signature:

```sh
gpg --keyserver hkps://keyserver.ubuntu.com \
  --recv-keys F09A933C0FE0331E558CA4E166CAB7EAA45DD781
gpg --verify archlinux-pinephone-pro-plasma-20260630.img.xz.sig
```

**The image has no boot loader.** The phone needs one in its SPI flash, as with
[Tow-Boot](https://tow-boot.org/devices/pine64-pinephonePro.html). If the only one is on the
internal storage, do not overwrite that storage.

With Tow-Boot, hold a volume key while turning the phone on, until after the second vibration:

| Key | Light | |
|---|---|---|
| Volume down | aqua | starts from the microSD card |
| Volume up | blue | the internal storage is a USB drive on the PC |

A card is enough for a look, but it was very slow. For the internal storage, connect the phone with
volume up. Writing **erases it, with every account and message on it**. `lsblk` shows which drive it
is: 115.2G on USB.

```sh
xz -dc archlinux-pinephone-pro-plasma-20260630.img.xz |
  sudo dd of=/dev/sdX bs=4M iflag=fullblock oflag=direct conv=fsync status=progress
```

This took 12 minutes. The system grows to the size of the storage on its first start.

The user is `alarm`, the password `123456`. Change it before the phone is on a network, then turn SSH
on, which the image has off:

```sh
passwd
sudo systemctl enable --now sshd
```

`ssh-copy-id alarm@danctnix.lan` on the PC saves typing the password there.

## 2. Put a4l on the phone

Build the arm64 host ART ([`tools/aosp/glibc-arm64`](../tools/aosp/glibc-arm64/README.md)) and an
arm64 a4l on the PC, then stage the runtime. `--prefix` is its place on the phone:

```sh
tools/stage-runtime.sh --arch aarch64 --out rt --prefix /home/alarm/a4l/rt \
  --boot-image --webview --cacerts
```

Copy to `~/a4l` on the phone:

- `a4l`, `rt`, and `android-id.py` and `wallet-unlock.py` from `tools/`
- `a4l-lib`, beside `a4l`: the libraries this image lacks (libc++, libc++abi, libunwind and
  sdbus-c++ 2), and the camera module, `libacl-camera.so`, for the libcamera it has. Build that
  with [`tools/build-camera-module.sh`](../tools/build-camera-module.sh) and a copy of the phone's
  libcamera headers and libraries. Without it a4l runs and has no camera.

The image has no rsync. This took a minute over Wi-Fi:

```sh
tar -cf - a4l a4l-lib rt | ssh alarm@danctnix.lan 'mkdir -p a4l && tar -C a4l -xf -'
```

`~/a4l/a4l --help` on the phone has to work with no `LD_LIBRARY_PATH` set: an app's icon starts it
that way, and does nothing if a library is not found.

## 3. Make a wallet

Android apps keep the keys to their logins in the desktop's wallet. This image has none at first, and
without one the logins are gone when the app ends. KDE offers to make one when a program asks for the
default wallet. Here a script of libsecret calls asked, before the Store was started.

- Choose **Blowfish**. GPG needs a key, and there is none.
- The phone logs in without a password, so nothing opens a wallet that has one. This setup used an
  **empty password**. Whoever can read the phone's storage can then read the wallet.

## 4. Play services and the Play Store

a4l does not contain or download them. Bring your own arm64 copies, each with all of its split APKs,
in `~/a4l/gms` and `~/a4l/vending`. `a4l verify <apk>` checks a file's signature and prints its
signer. Used here: Play services 26.39.63 (190400) and Play Store 54.3.08.

With the phone unlocked, start Play services in the background and then the Store:

```sh
cd ~/a4l
export WAYLAND_DISPLAY=wayland-0 XDG_RUNTIME_DIR=/run/user/$(id -u)
export ACL_RUNTIME=$PWD/rt ACL_BROKER=1 ACL_PRESENT_GPU=1 ACL_RUN_TIMEOUT=0
splits() { ls "$1"/split_*.apk | paste -sd:; }
ACL_SPLIT_APKS=$(splits gms) ./a4l run gms/base.apk --background &
ACL_PROCESSES=split ACL_SPLIT_APKS=$(splits vending) ./a4l run vending/base.apk --present
```

Sign in when the Store asks. **When the sign-in is done its window closes and the desktop shows. It has
not crashed**: the Store is behind it, in the app switcher.

The Store then updates itself and Play services, and installs a few parts of Google's own. Its window
closes once more. From here on it has an icon, **Play Store**. The icon called **Google** is Play
services: leave it installed.

## 5. Register the device

The Store may say that the device isn't certified. Google lets the owner of such a device register it:

1. `python3 ~/a4l/android-id.py` prints the ID Google gave the device. It is tied to your account: do
   not publish it.
2. Enter it at <https://www.google.com/android/uncertified>, signed in with the same account.
3. Do step 6, then restart the phone. Play services checks in on the first start after that.

Here the Store opened with no such message after the restart.

**Registering does not certify the device.** a4l does not pretend to be a certified one, and an app that
asks for that may refuse to run.

## 6. Start a4l at login

An app's icon asks a4l's broker to start the app. Two units in `~/.config/systemd/user` start the broker
and keep Play services running.

`a4l-broker.service`:

```ini
[Unit]
Description=a4l app broker
PartOf=graphical-session.target
After=graphical-session.target

[Service]
UMask=0077
Environment=ACL_RUNTIME=%h/a4l/rt ACL_PRESENT_GPU=1 ACL_RUN_TIMEOUT=0 ACL_KEYRING_PROMPT=0
Environment=ACL_AUDIO=pipewire
ExecStartPre=-/usr/bin/timeout 75 /usr/bin/python3 -I %h/a4l/wallet-unlock.py
ExecStart=%h/a4l/a4l broker
OOMPolicy=continue
Restart=on-failure
RestartSec=5
TimeoutStartSec=90

[Install]
WantedBy=graphical-session.target
```

Its `ACL_AUDIO` is the sound output of the apps it starts. Without it they are silent
([pi-audio.md](pi-audio.md)).

`OOMPolicy=continue` keeps the other apps when the phone runs out of memory and the kernel kills one.
systemd's default stops them all.

`a4l-play-services.service`:

```ini
[Unit]
Description=Google Play services in a4l
PartOf=graphical-session.target
Requires=a4l-broker.service
After=graphical-session.target a4l-broker.service

[Service]
UMask=0077
Environment=ACL_RUNTIME=%h/a4l/rt ACL_PRESENT_GPU=1 ACL_RUN_TIMEOUT=0 ACL_KEYRING_PROMPT=0
Environment=ACL_BROKER=1 ACL_BACKGROUND_KEEP=1
ExecStartPre=/usr/bin/sleep 3
ExecStart=%h/a4l/a4l run com.google.android.gms --background
Restart=on-failure
RestartSec=15

[Install]
WantedBy=graphical-session.target
```

Both name `graphical-session.target` in `After=`. Without it in the second, systemd finds a loop and
leaves Play services out.

```sh
systemctl --user daemon-reload
systemctl --user enable a4l-broker a4l-play-services
```

`disable` with the same names undoes it. The second unit is a choice: without it Play services starts
when an app needs it, and ends when none does.

## 7. Google's WebView

The WebView from `--webview` is AOSP's and is not updated. Install Android System WebView, by Google
LLC, from the Store:

```sh
~/a4l/a4l open com.android.vending \
  "--view=market://details?id=com.google.android.webview"
```

Apps started after that use it while it is the newer of the two, and the Store updates it like any app.
`ACL_WEBVIEW=builtin` goes back to AOSP's.

Do this before signing in to an app: many show their sign-in page in it.

## 8. Let the CPU speed up for scrolling

The kernel's default CPU settings raise the clock too slowly for a flick. The settings in
[pinephone-pro.md](pinephone-pro.md#scrolling-hitches-at-the-kernels-default-cpu-settings) are for
this system too: its kernel (6.18.37) runs the same governor with the same defaults. They were in
force at once on a PinePhone Pro. Their effect on the battery has not been measured.

## 9. Sound that does not skip, and swap

```sh
sudo pacman -S rtkit danctnix-zram-setup
```

Then restart the phone.

- `rtkit` lets PipeWire run its audio threads ahead of the apps. The image does not have it: PipeWire's
  threads then wait their turn with everything else, and sound skips while the phone is busy.
- `danctnix-zram-setup` is compressed swap, half the size of the memory. It replaces the image's
  `zramswap`. Without swap a large game can be killed as it starts.

Check both:

```sh
ps -eLo rtprio,comm | grep data-loop   # a number, not "-"
swapon --show                          # /dev/zram0
```

On a PinePhone Pro a game of about 1 GB skipped at its start without `rtkit`, was killed without swap,
and started with clean sound with both. Other work on the phone had ended by then too, so how much of
the clean sound is due to `rtkit` alone is not known.

## 10. After a system update

- Let the update finish before a restart, also when it looks stuck. One that was cut short left the new
  kernel's modules with the old kernel, and the phone started to a black screen.
- a4l decodes compressed sound (AAC, MP3, Opus) with the FFmpeg it was built for. After an update to
  another major version of FFmpeg, video plays and its sound is missing, and the log says
  `audio decode is off`. Build a4l again with the new version's headers.
- A microSD card written from the same image has the same file system IDs as the phone's storage, and
  `/etc/fstab` finds `/boot` by ID. Take the card out, or name the partitions in `/etc/fstab` by device:
  `/dev/mmcblk2p1` for `/boot` and `/dev/mmcblk2p2` for `/` on a PinePhone Pro.

## 11. After an update of a4l

There is nothing to do by hand. At the next login the broker compiles the installed apps for the new
a4l in the background, while the phone is on its charger, and repairs launcher entries. Apps work
before that is done; they start slower. `journalctl --user -u a4l-broker | grep acl.refresh` shows how
far it is.

## Not tried yet

On this system: calls, texts and the camera's pictures in an Android app.
