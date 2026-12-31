<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Provenance: original a4l index of this directory. No GPL-3.0 sources. -->

# Documentation

The design is in [`../plan.md`](../plan.md), and the source and license policy in
[`../PROVENANCE.md`](../PROVENANCE.md). This directory holds the rest. The code moves faster
than these documents: check a file's last change (`git log -1 -- docs/<file>`) before relying on
a status claim in it.

## How a4l works

| Document | Covers |
|---|---|
| [a4l-stack.svg](a4l-stack.svg) | The layers in the a4l process |
| [a4l-present-paths.svg](a4l-present-paths.svg) | A frame's way to the compositor on each present path |
| [ndk-scope.md](ndk-scope.md) | Loading an app's native libraries: the bionic linker, TLS, the arm64 port |
| [split-process-art.md](split-process-art.md) | arm64 with ART in its own bionic process |
| [looper-driven-present.md](looper-driven-present.md) | How the app's main looper drives frames |
| [font-scope.md](font-scope.md) | The system font map and font families |
| [browser-tab.md](browser-tab.md) | Web pages an app opens, and signing in through one |
| [adr/](adr/README.md) | Architecture decision records |

## Running on a board

| Document | Covers |
|---|---|
| [pi-audio.md](pi-audio.md) | Audio with no PipeWire (ALSA) |
| [pi-keyring.md](pi-keyring.md) | The keyring apps store secrets in |
| [pi-location.md](pi-location.md) | Location from a GNSS receiver |
| [device-checks.md](device-checks.md) | Checks by hand on a device: calls, texts, modem, GPS |
| [pi-network.md](pi-network.md) | Networking on a wired link |
| [danctnix.md](danctnix.md) | Getting started on DanctNIX on a PinePhone Pro, with Google Play |
| [pinephone-pro.md](pinephone-pro.md) | Settings on a PinePhone Pro: sound, microphone, CPU, sleep |
| [quiet-notifications.md](quiet-notifications.md) | Listing quiet notifications without a popup on Plasma Mobile |
| [pi-plan.md](pi-plan.md) | The Raspberry Pi and RK3588 bring-up plan |

## What runs

| Document | Covers |
|---|---|
| [app-corpus-status.md](app-corpus-status.md) | The F-Droid corpus, app by app |
| [screenshots.md](screenshots.md) | Taking a picture of a running app, with a4l or with Weston |

The larger apps are listed in the [README](../README.md).

## Project rules

| Document | Covers |
|---|---|
| [clean-room.md](clean-room.md) | The clean-room protocol |

## Bring-up notes

Written while a subsystem was first brought up on host ART. They record the reasoning and the
state at the time, and the code has moved on since.

| Document | Covers |
|---|---|
| [art-host-spike.md](art-host-spike.md) | The host ART decision (ADR-0001) |
| [framework-bootstrap.md](framework-bootstrap.md) | Booting the vendored framework |
| [phase2-scope.md](phase2-scope.md) | Getting real apps to execute |
| [app-path-scope.md](app-path-scope.md) | The first real `android.view.View` |
| [render-host-scope.md](render-host-scope.md) | Rendering with Skia |
| [resources-host-scope.md](resources-host-scope.md) | Resources and assets |
| [bluetooth-scope.md](bluetooth-scope.md) | `android.bluetooth` on BlueZ |
| [storage-scope.md](storage-scope.md) | Storage volumes on UDisks2 |
