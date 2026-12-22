<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Provenance: original a4l documentation; gpsd(8), gpsd_json(5) and the GeoClue2 D-Bus API.
     No GPL-3.0 sources. -->

# Location on a Raspberry Pi 4 or 5, and other systems with a GNSS receiver

An app's `android.location.LocationManager` is fed by one source (`src/svc/location`).
`ACL_LOCATION` names it:

| `ACL_LOCATION` | Source |
|---|---|
| unset, `auto` | gpsd, and GeoClue2 while gpsd has given no fix for 5 s |
| `gpsd` | a GNSS receiver behind gpsd |
| `geoclue` | GeoClue2 over D-Bus |
| `file:<capture>[?flags]` | a recorded gpsd stream played back (below) |
| `none` | none: no provider is enabled and no fix arrives |

GeoClue2 is there only where a4l was built with sdbus-c++.

`ACL_LOCATION_LATLON=lat,lon[,accuracy]` overrides all of them with one fixed point,
delivered each second as from a receiver at rest. It is for tests.

`auto` uses every fix gpsd gives, and a GeoClue2 fix only when gpsd has given none yet, or
none for more than 5 s. A desktop that has gpsd installed often has its socket listening with no receiver
behind it: there gpsd gives no fix, and GeoClue2's are used. With nothing at gpsd's address
the attempt is logged once, not as a warning, and retried, up to thirty seconds apart. On a
systemd machine that has gpsd's socket unit enabled, the attempt starts gpsd;
`ACL_LOCATION=geoclue` leaves gpsd alone. The source is called `auto` in the log, and says
when it changes over:

```
auto: gpsd first (started), geoclue2 when it has no fix for 5000 ms (started)
auto: no fix from gpsd yet; using geoclue2
auto: gpsd has a fix again; geoclue2 fixes are not used
auto: no fix from gpsd for 5500 ms; using geoclue2
```

The first change says "yet" when gpsd has given no fix at all; after one, it gives how long
gpsd has been silent.

a4l logs the source when an app first asks for a location:

```
location source: gpsd at localhost:2947
gpsd: connected to localhost:2947
gpsd: the receiver has no fix yet
gpsd: the receiver has a fix (3D)
```

## Smoothing fixes

`ACL_LOCATION_FILTER=kalman.cv` puts every fix of the source through a constant-velocity
Kalman filter, the one ivi-homescreen's location service has. Each fix is corrected at its own
time; the app gets the estimate, with a speed and, above 0.5 m/s, a bearing from the filter,
and an accuracy from its covariance, never better than the fix's own. A fix the filter finds
too far from where it expected corrects nothing; three in a row start it again from the newest. `?q=<value>` sets how much
the velocity may change, in m²/s³: the default, 1, suits a road vehicle; a device that stays
put or walks wants less.

```
location filter: kalman.cv (q=1)
```

On made-up tracks with 5 m of noise on each axis, a fix a second (tests/unit/
location_kalman_test.cpp):

| Track | q | Raw error | Filtered |
|---|---|---|---|
| straight, 10 m/s | 1 | 7.1 m | 4.7 m |
| standing still | 1 | 7.4 m | 4.6 m, at a speed of 1.8 m/s |
| standing still | 0.01 | 7.4 m | 2.8 m, at a speed of 0.2 m/s |

A real receiver is another matter. On the Pi 4's u-blox, standing still with 16-18 satellites
heard, raw and filtered probes ran side by side for 5 minutes, a fix a second:

| | Raw | q=1 | q=0.01 |
|---|---|---|---|
| Spread from the mean, RMS | 4.9 m | 5.0 m | 5.0 m |
| Step between fixes, RMS | 0.28 m | 0.27 m | 0.26 m |
| Largest step | 1.1 m | 1.0 m | 0.9 m |
| Accuracy, median, before the floor | 6.5 m (the receiver's) | 4.5 m | 2.9 m |

The receiver runs its own navigation filter, so its fixes barely jitter, and what is left is a
slow drift that a second filter cannot see. The covariance takes each fix's error as
independent and shrinks the radius anyway: q=0.01 claimed 2.9 m for a 5 m spread. That is why
the accuracy given out is never smaller than the fix's own. With the antenna's view blocked
(3 satellites heard, a 2D fix) the filter cut the largest step from 16-20 m to 5-7 m, but the
fixes still drifted over 150-250 m. Leave the filter off for a receiver like this; it helps a
source whose error is new on every fix, such as a bare receiver with no filter of its own.

## What an app can ask for

Every request runs from the one source. It starts on the first request and stops when the
last one is removed.

- `requestLocationUpdates` with a listener or a `PendingIntent`. A `PendingIntent` gets each
  fix as `KEY_LOCATION_CHANGED`.
- `getCurrentLocation`. A fix up to 30 s old answers at once. Otherwise the call waits for
  the next fix, and answers `null` when the request's duration ends (30 s at most).
- `getLastKnownLocation`, and `requestFlush`. a4l keeps no batch of fixes, so a flush
  completes at once.
- GNSS status callbacks. They hear the source start and stop, the time to its first fix, and
  the satellites in view. The satellites come from gpsd's `SKY` reports, live or replayed:
  each one's system, number, signal, elevation and azimuth, and whether the fix used it.
  A satellite heard on two or three bands is an entry per band, each with its carrier
  frequency: L1, L2, L5, E5a, E5b, E6, B1I, B1C, B2I, B2a, B3I, GLONASS L1 and L2 by
  frequency slot, and NavIC L5.
  GeoClue2 knows no satellites. Where its position comes from a modem's receiver, a4l reads
  them from ModemManager instead: see "A modem's receiver" below. Registering a callback
  does not start the source.
- NMEA listeners (`addNmeaListener`). They get the receiver's sentences as gpsd passes them
  on, live or replayed, each stamped with the wall-clock time it came, as on a phone. a4l
  passes on only `$` sentences of printable ASCII, 200 characters at most. Like GNSS status,
  a listener hears the receiver only while a location request runs it, and GeoClue2 has no
  NMEA; a modem's receiver gives its sentences through ModemManager. gpsd is asked for the
  sentences only while a listener is registered (about 30 lines a second from the Pi 4's
  u-blox); adding or removing the last one asks again on the open connection.
- A modem's receiver. On a phone the receiver is in the modem, and GeoClue2 runs it: an app's
  request for a precise location makes GeoClue2 turn the receiver on, and the last client
  leaving turns it off. GeoClue2 gives the position only. While it is the source, a4l reads
  the receiver's sentences from ModemManager (`Modem.Location.GetLocation`) once a second,
  and from them come the satellites of GNSS status (`GSV`, and `GSA` for those the fix
  used), the NMEA listener's sentences, and the accuracy. GeoClue 2.7 states a satellite
  fix's accuracy as 0, 1 or 3 m, a step of the dilution of precision; a4l gives the
  receiver's horizontal dilution times 5 m where that is the larger, so a fix at HDOP 1.2
  says 6 m. a4l turns nothing on in the modem and needs no privilege for this. With no
  modem, no ModemManager, or a session that may not read the modem's location, there are
  no satellites and the accuracy is GeoClue2's; it looks again every 10 s. On a PinePhone
  Pro (Quectel EG25-G) indoors: 18 satellites in view, 10 GPS and 8 GLONASS, none used,
  and 7 sentences a second. GLONASS, Galileo and BeiDou entries carry no carrier
  frequency: NMEA does not give the signal in a form that is the same across receivers.
- Proximity alerts (`addProximityAlert`, `removeProximityAlert`), as AOSP keeps them: inside
  is within the larger of the radius and the fix's accuracy. Coming inside sends the
  `PendingIntent` with `KEY_PROXIMITY_ENTERING` true; going out sends false, only after an
  enter. A new alert is checked against the last fix if it is under 5 minutes old, and an
  expired one is removed at the next fix. Alerts keep the source running.

Not answered: GNSS measurements and navigation messages, and batching. gpsd does not pass
raw measurements on, so `getGnssCapabilities` reports none, a measurements or navigation
message listener is taken but never called, and `getGnssBatchSize` is 0, which tells an app
to ask for fixes as they come.

## gpsd

a4l reads gpsd's JSON socket. It is not linked with libgps, so one a4l binary works with
any gpsd that speaks the protocol. `ACL_GPSD` is where the daemon is, `host`, `host:port`,
`:port` or `[ipv6]:port`; it is `localhost:2947` when not set.

```sh
ACL_LOCATION=gpsd a4l run app.apk --present
ACL_LOCATION=gpsd ACL_GPSD=192.168.1.20 a4l run app.apk --present   # a receiver elsewhere
```

A fix is delivered for every position report gpsd sends, about one a second and with some
receivers two. From the report a4l takes the latitude and longitude, the height above the
WGS84 ellipsoid (`altHAE`, with a 3D fix), the speed, the track as the bearing, `eph` as
the accuracy (the larger of `epx` and `epy` without it) and the time.

The daemon does not have to be running when the app starts, and may be restarted under
it: a4l retries, a second apart at first and up to thirty.

Until the receiver has a fix there is no location, and the provider still reads as
enabled, as on a phone that is indoors.

### Setting gpsd up on Debian

```sh
sudo apt install gpsd gpsd-clients
```

A USB receiver that is plugged in after that is added by gpsd's udev rule. For one that was
already plugged in, or a serial one, name it in `/etc/default/gpsd`:

```sh
DEVICES="/dev/ttyACM0"
GPSD_OPTIONS="-n"
```

`-n` has gpsd read the receiver before a client connects, so the first fix is not waited
for after the app starts. Then:

```sh
sudo systemctl restart gpsd.socket gpsd.service
cgps        # from gpsd-clients: the fix as gpsd has it
```

`acl-location-probe` (built with a4l, not installed) prints what a4l gets. On a board, copy it
from the build (`src/svc/location/`) next to the staged a4l, where it finds a4l's libraries:

```sh
ACL_LOCATION=gpsd acl-location-probe
```

## GeoClue2 on a board with no desktop

GeoClue2, as Debian sets it up, expects a location agent. A desktop session runs one; a board
with no desktop does not, and GeoClue 2.7 then holds every new client at `Manager.GetClient`
without answering. a4l gives
each GeoClue call 5 s and makes them on a thread of its own, so an app that asks for a location
is not held up; the log says which call failed:

```
GeoClue2 GetClient failed (org.freedesktop.DBus.Error.Timeout: ...); no location updates
```

To use GeoClue2 there, run GeoClue's own agent as the user who runs a4l, and allow a4l's
DesktopId (`acl`, or what `ACL_GEOCLUE_DESKTOP_ID` names) in a drop-in:

```
/usr/libexec/geoclue-2.0/demos/agent &
```

```
# /etc/geoclue/conf.d/90-a4l.conf
[acl]
allowed=true
system=true
users=
```

On a Raspberry Pi 4 with Debian's geoclue-2.0 2.7.2, `GetClient` answered in under 200 ms
with the agent and that drop-in, and was still unanswered after 30 s without the agent.
GeoClue stops itself after 60 s with no clients; the agent stays running and registers again
when the next client starts GeoClue, so `GetClient` answers in about 170 ms from a stopped
GeoClue and 5 ms from a running one. Emptying the agent
whitelist in a drop-in did not help: `GetClient` still went unanswered, and the agent no
longer helped either. Where gpsd has the receiver, `ACL_LOCATION=gpsd` needs neither.

## Replaying a drive

A drive recorded once from gpsd can be played back as the location, on a machine with no
receiver:

```sh
gpspipe -w > drive.jsonl                                        # record, where the receiver is
ACL_LOCATION=file:drive.jsonl a4l run app.apk --present         # play back at the recorded pace
ACL_LOCATION='file:drive.jsonl?loop' a4l run app.apk --present  # and again from the start
```

The flags, after `?` and separated by `,` or `&`: `realtime` (the default) waits between
fixes as long as the recording did; `fast` does not wait; `loop` starts again at the end.

Each position report (a TPV with a 2D or 3D fix) is a fix, taken as from a live gpsd. Its
time is moved so the first is the moment the replay started, keeping the recorded spacing,
and the times go on across a loop. A report with no time is a second after the one before,
and a gap of more than a minute in the recording is played as a second. A capture that
cannot be read is no source, as `none` is.

### Captures from activity files, and made-up ones

`tools/gps-track.py` writes the same form from a Garmin FIT activity, a TCX or GPX file,
or a made-up track, with no Python package beyond the standard library:

```sh
tools/gps-track.py ride.fit -o ride.jsonl --geoid 47.5
tools/gps-track.py trip.gpx -o trip.jsonl --rate 1
tools/gps-track.py route.gpx -o route.jsonl --speed 13.9   # a route: points, no times
tools/gps-track.py --synth turn -o turn.jsonl              # straight, turn, stop, outage
```

- Speed is the file's where it has one (FIT, TCX), and from the distance to the points on
  either side where it has not (GPX). The bearing is from the point before. The accuracy
  is `--eph`, 5 m unless given.
- The files hold height above sea level, and a fix's altitude is height above the WGS84
  ellipsoid. `--geoid` is the difference where the track is, in meters, as a map of geoid
  heights gives it: with it the height is written as the fix's altitude (`altHAE`);
  without it, only as `altMSL`, which a4l does not take, and the fixes have no altitude.
- `--rate` resamples to one fix every so many seconds, interpolating between points, but
  not across a pause of over a minute. A route has no times: `--speed` spaces its points
  by distance.
- `--synth` tracks are around a made-up place (`--origin`), with seeded noise
  (`--noise`, `--seed`), so the same arguments give the same file.

A track of your own is where you went: keep it, and what it is converted to, out of
anything shared.

## What was checked, and what was not

On x86-64 Fedora with gpsd 3.27.5: a gpsd started for the purpose, reading made-up NMEA
(RMC, GGA, GSA) from a pty, and `acl-location-probe` on it. The position, height, speed,
bearing and time were the ones sent; gpsd gave two reports a second for that input.

The `location-gpsd` test runs the probe against a stand-in gpsd: the handshake, a report
split across two packets, a connection the daemon drops and the reconnection, and no
daemon at all. `location-replay` plays a capture fast, at its recorded pace, looping and
with untimed reports, and runs `auto` against a stand-in gpsd. The rule `auto` uses to
choose between its two sources is in the unit tests, with a clock the test sets.

`gps-track` converts FIT, TCX and GPX files made in the test, refuses files that are not
what they say, and replays a converted FIT activity. A FIT activity, and its TCX and GPX
exports from the same device, converted to the same positions and heights, and the FIT
and TCX to the same speeds.

`location-gpsd` also checks the satellites of a `SKY` report: those an older gpsd
places by PRN only, and those a newer one gives a system and number. The unit tests cover
GPS, SBAS, GLONASS, QZSS, BeiDou and Galileo (not NavIC), and reports that list no
satellites. The `app-service`
test asks for a location the ways listed above, against the fixed point, and has a GNSS
status callback hear the start and the first fix. `location-app` runs an app against a
stand-in gpsd that gives satellites and no fix for 4 s: `getCurrentLocation` answers null when
a 1 s duration ends, a cancelled one is dropped and the source stops, and the next is answered
with the first fix; the app's GNSS status callback sees the satellites, and the source start and
stop around each request.

`location-auto` runs `auto` with a stand-in gpsd that goes silent for 8 s and comes back, and a
stand-in GeoClue2 on a private bus standing in for the system bus: gpsd's fixes, then
GeoClue2's 5 s into the silence, then gpsd's again. It fails with a 1 s silence window.

Against a real GeoClue2 (an x86-64 desktop, GNOME's agent): `ACL_LOCATION=geoclue` gave
three fixes in 22 s at its network estimate's accuracy (25 km), the first of them GeoClue's
cached one; `auto` with no gpsd listening started both sources, said it was using GeoClue2,
and gave its fixes. The Raspberry Pi 4 has no GeoClue2 installed.

Not checked: an app (the path from the hub to `LocationManager` is the one the other
sources use), a remote gpsd, IPv6, and a gpsd older than 3.20, which has no `altHAE` and
so gives no height.
