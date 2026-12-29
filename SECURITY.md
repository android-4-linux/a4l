<!-- SPDX-License-Identifier: Apache-2.0 -->
# Security policy

## Reporting a vulnerability

Report privately through GitHub, not in a public issue:
**[Security → Report a vulnerability](https://github.com/android-4-linux/a4l/security/advisories/new)**.
That opens a private advisory visible only to the maintainers, and it is the only reporting
channel this project offers — there is no security mailing list.

This is a small project worked on in the open. Expect acknowledgment within about a week. If a
report turns out to be valid, the fix, the advisory and the credit all land together; if it turns
out not to be, you will get the reasoning rather than silence.

## What is supported

`main` and the latest tagged release. Releases are source only: there are no published binaries.
A fix lands on `main` and goes out in the next release; there is no backport branch. A report
against an older release, or a commit that is no longer in `main`, will be assessed against
`main`.

## Posture you should know before reporting

Three properties of the current state are **known, documented and not vulnerabilities** — they are
where the project is, stated so that nobody spends a report on them:

- **APK signatures are checked, and not required unless you ask.** `a4l run` verifies an APK's
  v2, v3 or v3.1 signature once, before executing any of it (`src/pkg/apk_verify.cpp`). By
  default it refuses an APK whose signature is present and fails, and runs an unsigned APK with a
  warning, because development builds are unsigned. `--verify=require` runs only an APK that
  verifies. `--signer=<sha256>` runs only an APK signed by that certificate, and
  `a4l verify <app.apk>` prints the digest to pin. Under either of those two options a4l does not
  run the file you named: it copies the APK into its own cache (`~/.cache/a4l/verified/`, mode
  0700), verifies the copy, and runs the copy and the native libraries extracted beside it, so
  the bytes verified are the bytes run even if the original is replaced. In the default mode the
  check is a report on the file as it was read, and the runtime reads that path again. Not
  checked: v1 (JAR) signatures, fs-verity digests, and a key-rotation lineage. Two limits
  remain. A valid signature says who signed the code, not that the code is safe. And the cache
  is protected by file ownership, so a process already running as you can rewrite it.
  The copy runs without code compiled ahead of time: what an install compiles lies beside the
  installed APK and is not used, since the signature does not cover it. An installed app runs
  from the JIT under these two options, and that is intended (#667).
- **The default has no sandbox, and the sandbox that exists is not finished.** By default an app's
  native code runs as arbitrary code in a4l's single glibc process, with no per-app UID, SELinux
  domain or seccomp filter of the kind on-device Android provides, so it can reach ART, Mesa and
  the Wayland connection. [`docs/adr/ADR-0009`](docs/adr/ADR-0009-containment-process-boundary.md)
  puts everything an APK supplies in a confined child process that holds no display, audio or
  session connection, and lists the five conditions (C1-C5) that gate any claim to run untrusted
  APKs. C1, signature verification, is met with the limits above. C2 and C4 are met on x86-64:
  `a4l run --split` runs the app in a child process inside a bubblewrap sandbox (its own user,
  mount, pid, ipc and network namespaces; no home directory, no `/run`, no network) under a
  seccomp allowlist, and the first process keeps the display. C5 is met for that path: the first
  process validates each frame the child sends against the kernel's own account of the buffer, and
  its receive path is fuzzed. C3 is met: Flutter and libGDX apps render under `--split`, and
  decoded video is shown there (one fixture app, H.264). Audio (`SoundPool`, `AudioTrack`) is
  played by the first process, which checks each write. The sandbox has had no review outside
  the project, its system call list was recorded from nine apps with no input and no network,
  and the GPU render node stays reachable from inside it. `--split=unconfined` and
  `--net=host` each remove part of it and say so when used.
- **Installing is asked for, and an app is who it says it is.** An install session
  (`PackageInstaller`) is served inside the app's own process. Before it installs or uninstalls,
  the app needs the user's answer in the permission store (`install-apps`): a dialog asks
  once, as for the microphone, and the answer is kept for the app. The Play Store and Play
  services are not asked, as the holders of Android's install permission are not. The session
  also checks what it installs (APK signatures, one package, the same signers as the version
  installed, or a key they rotated to, and no lower version unless a downgrade is asked for).
  None of this is a boundary. The check runs in the app's process, and the name it is made
  for is the one the app registered with the broker, which the broker takes from the app:
  every app runs as the same host user, so the broker tells apps apart and does not keep one
  from another. An app that registers as the Play Store is not asked; one that registers as
  an installer's package can uninstall what that installer installed, with its data; and an
  app can write the package directory itself without a session. Under `--split` the app
  process has no home directory and cannot do the last; the rest holds there too.

- **One answer makes an app the text message app.** An app that asks for Android's SMS role
  (`RoleManager.ROLE_SMS`) is asked about once ("be your text message app", `sms-app` in the
  permission store), and a yes lets it read and send text messages and see the phone's status,
  its number and the SIM card's serial number (ICCID), with no further question: that is
  what the role is on Android, where it brings the right to the device's identifiers. a4l
  gives the ICCID and none of the others (IMEI, IMSI). Only an app
  whose manifest can take a message is offered it. More than one app can be given it; a4l does
  not take it from the first when a second is allowed. As with every answer in the store, the
  check runs in the app's process and is not a boundary.

- **An app is shown the user's accounts after one answer.** An app signed with another key than
  the one that keeps the accounts (Play services, for Google's) is told of none. When it looks for
  them, is on the screen, and there are some, the user is asked once whether it may see them
  (`accounts` in the permission store). A yes gives it the accounts' names, email addresses among
  them, and lets it ask the app that keeps them to sign in with one; passwords, user data and
  tokens stay refused. Android shows them to an app with the contacts permission as well. a4l
  does not: it reports that permission as granted to every app that declares it. The app that
  keeps the accounts makes the check, but any app can write the store, so it is not a boundary.

- **Text messages are kept in a file of the user's.** Android's SMS store is one SQLite file,
  `$XDG_DATA_HOME/a4l/telephony/mmssms.db`, readable by the user alone (0600, in a 0700
  directory) and not encrypted. It holds what the default SMS app wrote. An app reads it
  through `content://sms` only with READ_SMS allowed, and writes it only with the SMS role;
  any process of the user's can open the file itself. While an app has the SMS role, the
  broker reads each SMS that comes and keeps it in a file of its own beside the store
  (`kept/`, the same modes) until that app has been given it; with no such app it reads
  none. The desktop notification for a kept message names its sender, which so goes to
  the desktop's notification service and can show on a locked screen; the text does
  not.

The consequence is the thing to take away: **treat an APK you run under a4l as native code running
with your own privileges, because that is what it is.** Running an untrusted APK is not yet a
supported use, with or without `--split`. `docs/ndk-scope.md` has the full reasoning for the first two points.

A report that a4l executes untrusted code it was asked to execute is therefore expected behavior.
A report that a4l can be made to execute code it was *not* asked to execute — a path traversal out
of an APK, a parser bug reachable from a crafted APK, a loader that resolves a library from outside
the app's own directories — is a vulnerability, and is wanted. So is a way out of the `--split`
sandbox: a file, socket, process or device the app process reaches that ADR-0009's "C4 as built"
says it cannot, or a message from the app process that makes the first process crash, leak or
hand the compositor something ADR-0009's "C5 as built" says it refuses.

## In scope

The code this project is responsible for: `src/`, `pkg/`, `tools/`, `scripts/`, the Meson build,
and the CI workflow and its gates.

## Out of scope

Third-party code this project consumes rather than writes. Report those upstream, where they can
actually be fixed:

| Component | Report to |
| --- | --- |
| AOSP framework sources, the pinned manifest's projects | [Android](https://source.android.com/docs/security/overview/report-bugs) |
| Skia | [Skia / Chromium](https://www.chromium.org/Home/chromium-security/reporting-security-bugs/) |
| `wayland-protocols` XML | [Wayland](https://gitlab.freedesktop.org/wayland/wayland-protocols) |
| `catch2`, `pugixml`, `drm-cxx`, `dmabuf-codec`, `wayland-cxx-scanner` | their own repositories |

A vulnerability in one of those that a4l's own use makes *worse* — a bad default, a check we skip,
a privilege we hold that we should not — is in scope here, and worth saying so in the report.

## Supply chain

Stated because it is what a reporter would otherwise have to work out:

- Every third-party action is pinned to a full-length commit sha, enforced both by
  `scripts/check-action-pins.sh` in CI and by GitHub's own `sha_pinning_required` on the
  repository, so a moved upstream tag cannot change what runs.
- `main` requires all CI checks and cannot be pushed to directly or force-pushed.
- Secret scanning and push protection are on. Dependabot proposes action updates; Meson wrap
  dependencies are updated by hand.
- The AOSP tree is pinned by a manifest naming all 1145 projects at explicit shas, not by a tag.
  `PROVENANCE.md` governs what may enter this tree at all.
