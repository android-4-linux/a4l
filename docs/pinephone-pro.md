<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Provenance: original a4l documentation; measurements on a PinePhone Pro. No GPL-3.0 sources. -->

# Scrolling on a PinePhone Pro hitches at the kernel's default CPU settings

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

The second command applies them at once. The file is there for systemd to apply them again at
each boot; that has not been checked across a restart. To see what is in force:

```sh
grep . /sys/devices/system/cpu/cpufreq/policy*/conservative/{up_threshold,freq_step,sampling_down_factor}
```

With these settings the idle phone was at its lowest clock 93-95% of the time. The battery
current with and without them has not been compared.

Scrolling in Firefox is better with them, judged by hand, and still hitches at times. Some
frames took about 200 ms at any clock; their cause has not been found.

To go back to the defaults, remove the file and restart the phone.
