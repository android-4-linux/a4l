<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Provenance: original a4l documentation. No GPL-3.0 sources. -->

# Checks on a device

Some of what a4l does cannot be shown without hardware and a person: a call has to be heard,
a text has to come from another phone, a satellite receiver needs the sky. The test suite
covers the code against stand-ins (a ModemManager, a GeoClue2, a recorded receiver). The four
apps here cover the rest, on a phone or a board with a modem, by hand.

Each app is one screen of large text and buttons. It logs counts, lengths and states under
its own tag, and never a phone number, a message's text or a coordinate, so a log can be
passed on.

| App | Fixture | Log tag | Asks for |
| --- | --- | --- | --- |
| GPS walk test | `device_gps_walk` | `GPSWALK:` | precise location |
| Call test | `device_call` | `CALLAPP:` | phone state, call log, calling, answering |
| Text test | `device_text` | `SMSIN:` | receiving and sending texts |
| Modem readout | `device_modem` | `TEL:` | phone state |

## Building and running

    ACL_AOSP_ROOT=<aosp> tools/build-fixture-apk.py device_gps_walk gpswalk.apk

The APK is plain Java, so the one file serves every architecture. It is not signed: run it
with `--verify=off`. Copy it to the device and run it as any app, from the device's own
session, not from an ssh login:

    systemd-run --user --collect a4l run gpswalk.apk --runtime <runtime> --verify=off

The session matters for calls. ModemManager lets only an active local session make and
answer them, and a program started over ssh is not one: the app then says the call was not
allowed. Texts and the modem's state do not have that limit. `device-apps` in the suite builds
all four and runs the GPS walk app on a recorded receiver.

## GPS walk test

Start it, allow precise location, and go outside. The screen is on for the whole run. It
shows, and logs every 15 s:

- the receiver's sentences, counted. A count that stays at zero with positions arriving means
  the sentences do not reach a4l: see "A modem's receiver" in
  [pi-location.md](pi-location.md).
- satellites in view and used, and the strongest signal. In view with none used is a
  receiver that hears satellites and has no fix yet, which is what indoors looks like.
- the time to the first position, the number of positions, and their source (`gps`).
- the accuracy, the speed, and the distance from the first position.

A good run has a first position within a few minutes of open sky, a position a second after
that, an accuracy of a few meters to some tens, and a distance that follows the walk. The log
line is

    run=75s nmea=640 view=21 used=16 signal=32 fixes=11 ttff=64s acc=4m src=gps moved=40m far=41m

A device that turns its receiver off between requests starts cold each time: a first position
after two minutes or more is the receiver, not a4l. Check the battery first; the receiver and
the screen together use a phone's charge quickly.

## Call test

Needs a second phone. The screen shows the call state and the caller's number length.

1. Call the device and let it ring: the state goes to ringing and back to idle.
2. Call again and press Answer. The call connects, there is sound both ways, and a
   notification says "In a call" with a button to hang up.
3. Press Hang up, or hang up from the notification, or stop the app: each ends the call.
4. Press "Call back the last caller": the second phone rings.

The desktop's own dialer may show its incoming-call screen over the app as well; either can
answer. The sound of a call is the device's business, not a4l's: it needs the call audio
services its distribution ships, and a4l only asks ModemManager for the call.

## Text test

Needs a second phone.

1. Send the device a text. The screen counts it, with the number of parts and the lengths.
2. Press the reply button: the second phone gets a short text with an emoji in it.
3. Press "Reply with a long text": the second phone gets one long message, sent in four
   parts. Send it back; the app says whether what came is the same text.

The short reply asks for a delivery report. Whether one comes is up to the network; many
never send them, and the app then logs the reply's result and nothing more.

## Modem readout

Shows what `TelephonyManager` and `ConnectivityManager` tell an app, refreshed as it changes:
the operator, the network type, the signal level, whether data is on and which network is
the active one, and the call state. Compare it with the desktop's own indicator. Turning
Wi-Fi off should move the active network to the modem's and back.
