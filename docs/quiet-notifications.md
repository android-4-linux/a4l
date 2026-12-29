<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Provenance: original a4l documentation; tried on a PinePhone Pro. No GPL-3.0 sources. -->

# Quiet notifications

Android lists a notification below high importance without showing it over the screen. a4l sends
one with the low urgency of the desktop's specification. Plasma Mobile 5.27.10 pops that up as well;
with its `LowPriorityPopups=false` it does not, but its list does not show it either.

It does list one from an app whose popups are off. Give a4l an entry for the quiet ones:

```sh
E=io.github.android_4_linux.a4l.quiet
printf '[Desktop Entry]\nType=Application\nName=a4l quiet\nExec=true\nNoDisplay=true\n' \
  > ~/.local/share/applications/$E.desktop
for kv in 'ShowPopups false' 'ShowInHistory true'; do
  set -- $kv
  kwriteconfig5 --file plasmanotifyrc --group Applications --group $E --key $1 --type bool $2
done
```

and set `ACL_NOTIFY_QUIET_ENTRY=io.github.android_4_linux.a4l.quiet` for the broker, which gives it
to every app it starts, or for `a4l run`. They then stay in the list until the user or the app takes
them away. Plasma reads the settings when it starts.
Without the settings, do not set the variable: they would pop up and stay up.
