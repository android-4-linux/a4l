<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Provenance: original a4l documentation; measurements on a PinePhone Pro. No GPL-3.0 sources. -->

# Settings on a PinePhone Pro

What was changed on the phone a4l is tried on: Manjaro ARM, kernel 6.7.5, Plasma Mobile 5.27.10,
PulseAudio. a4l itself changes none of it.

| Setting | For | Needed |
|---|---|---|
| [Sound at 48 kHz](#sound-at-48-khz) | Calls: speaker and microphone at once | Yes, for calls |
| [Broker at login](#the-broker-at-login) | Texts that come while no app runs | Yes, for texts |
| [Microphone volume](#microphone-volume) | Being heard in calls and voice messages | Recommended |
| [CPU clock](#scrolling-hitches-at-the-kernels-default-cpu-settings) | Smoother scrolling | Recommended |
| [File index](#file-index) | Less work beside the apps | Recommended |
| [Quiet notifications](quiet-notifications.md) | Listing them without a popup | Preference |
| [Screen and sleep](#screen-and-sleep) | Battery | Preference |

## Sound at 48 kHz

The speaker and the microphone share one clock. PulseAudio ran the microphone at 44100 Hz and moved
the speaker to 48000 Hz for a call, and both stopped: 3 of 3 tries without a4l. With one rate for
both, 4 of 4 worked. In `~/.config/pulse/daemon.conf`:

```
default-sample-rate = 48000
alternate-sample-rate = 48000
```

Then `systemctl --user restart pulseaudio.service`. `pactl info` shows the rate. To undo it, remove
the two lines and restart the service again.

## The broker at login

A text that comes while no app runs is heard only by a broker that runs:

```sh
systemctl --user enable --now a4l-broker.service
```

`systemctl --user disable --now a4l-broker.service` undoes it. The phone runs a unit of its own
with the same `WantedBy=default.target`, as its a4l is not installed.

## Microphone volume

Speech in a voice message was at -45 dB, peaks at -27 dB. With 20 dB more it was at -25 dB, peaks
at -6 dB, without clipping:

```sh
pactl set-source-volume @DEFAULT_SOURCE@ 215%
```

PulseAudio keeps it over a restart. `100%` undoes it. The gain is in software. The mixer's
`IN2 Boost` is the headset's microphone and does nothing for the phone's own.

## Scrolling hitches at the kernel's default CPU settings

The phone's kernel (Manjaro ARM, 6.7.5) runs the `conservative` CPU governor. It raises the
clock in steps of 5% and only above 80% load. A frame of a scrolling page is over before the
clock has moved: the two fast cores stayed at 600 of 1500 MHz while Firefox scrolled.

These settings go to the full clock in one step at 40% load and hold it for longer:

| Setting | Default | Set to |
|---|---:|---:|
| `up_threshold` | 80 | 40 |
| `freq_step` | 5 | 100 |
| `sampling_down_factor` | 1 | 10 |

`policy0` is the four slow cores and `policy4` the two fast ones. On the phone:

```sh
sudo tee /etc/tmpfiles.d/cpu-responsive.conf <<'EOF'
w /sys/devices/system/cpu/cpufreq/policy0/conservative/up_threshold - - - - 40
w /sys/devices/system/cpu/cpufreq/policy0/conservative/freq_step - - - - 100
w /sys/devices/system/cpu/cpufreq/policy0/conservative/sampling_down_factor - - - - 10
w /sys/devices/system/cpu/cpufreq/policy4/conservative/up_threshold - - - - 40
w /sys/devices/system/cpu/cpufreq/policy4/conservative/freq_step - - - - 100
w /sys/devices/system/cpu/cpufreq/policy4/conservative/sampling_down_factor - - - - 10
EOF
sudo systemd-tmpfiles --create /etc/tmpfiles.d/cpu-responsive.conf
```

The second command applies them at once, and systemd applies the file again at each boot: all
six values were back after a restart. To see what is in force:

```sh
grep . /sys/devices/system/cpu/cpufreq/policy*/conservative/{up_threshold,freq_step,sampling_down_factor}
```

With these settings the idle phone was at its lowest clock 93-95% of the time. The battery
current with and without them has not been compared.

Scrolling in Firefox is better with them, judged by hand, and still hitches at times. Some
frames took about 200 ms at any clock; their cause has not been found.

To go back to the defaults, remove the file and restart the phone.

## File index

Plasma's file index (Baloo) reads what is under the home directory, a4l's app files too. Leave out
the directory they are in, here `~/a4l`:

```sh
balooctl config add excludeFolders ~/a4l
```

`balooctl config rm excludeFolders ~/a4l` undoes it.

## Screen and sleep

The phone dims after 30 s, turns the screen off after 60 s and sleeps after 5 minutes. The
values are in `~/.config/powermanagementprofilesrc`, once each for `AC`, `Battery` and `LowBattery`:

| Group | Key | Value | Unit |
|---|---|---:|---|
| `DimDisplay` | `idleTime` | 30000 | ms |
| `DPMSControl` | `idleTime` | 60 | s |
| `SuspendSession` | `idleTime` | 300000 | ms |

With 60000 in `DPMSControl` the screen dimmed and did not turn off. For example:

```sh
kwriteconfig5 --file powermanagementprofilesrc --group Battery --group DPMSControl --key idleTime 60
```

KDE's power service reads the file at login, or when told to:

```sh
for m in reparseConfiguration refreshStatus; do
  gdbus call --session --dest org.kde.Solid.PowerManagement \
    --object-path /org/kde/Solid/PowerManagement --method org.kde.Solid.PowerManagement.$m
done
```
