#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l tooling. No GPL-3.0 sources.
#
# Gives an app two storages, as Android has: the ordinary one (its data directory) and the
# device-protected one (user_de in it). An app first run with a newer a4l has both. One whose
# data is older keeps a single directory for both, because nothing tells whose a file is.
#
# This copies what is in the data directory to user_de, so each storage starts with every file
# and nothing is moved or deleted. Close the app first, and whatever runs beside it. To go
# back, close it again and delete user_de; what the app has since put there is lost.
#
# Usage: split-app-storage.sh [--dry-run] <package>
# Env:   XDG_DATA_HOME   where a4l keeps app data (default: ~/.local/share)
set -euo pipefail

me=$(basename "$0")
die() { echo "$me: $*" >&2; exit 1; }

dry=0
if [ "${1:-}" = "--dry-run" ]; then dry=1; shift; fi
[ $# -eq 1 ] || { echo "usage: $me [--dry-run] <package>" >&2; exit 2; }
pkg=$1
[[ "$pkg" =~ ^[A-Za-z][A-Za-z0-9_]*(\.[A-Za-z][A-Za-z0-9_]*)+$ ]] || die "not a package name: $pkg"

base=${XDG_DATA_HOME:-$HOME/.local/share}
case "$base" in /*) ;; *) die "XDG_DATA_HOME is not absolute" ;; esac
dir=$base/a4l/$pkg
if [ ! -d "$dir" ] || [ -L "$dir" ]; then die "$dir is not a directory"; fi
[ -O "$dir" ] || die "$dir is not yours"
if [ -e "$dir/user_de" ] || [ -L "$dir/user_de" ]; then
  echo "$me: $pkg has two storages already"
  exit 0
fi

# A process that has a file of the app's open would be copied in the middle of its writing.
# /proc names a file by its real path.
real=$(realpath -e "$dir")
busy=$(find /proc/[0-9]*/fd -maxdepth 1 -lname "$real/*" -printf '%h\n' 2>/dev/null |
       cut -d/ -f3 | sort -u | tr '\n' ' ' || true)
[ -z "$busy" ] || die "$pkg is running (pid $busy): close it first"

# Not copied: files on the app's "external" storage, which both storages share, and a4l's own
# notes, which it reads from the data directory only (the accounts among them).
skip=(external android_id a4l_accounts.json a4l_components .a4l_components.lock .a4l-boot-id)
names=()
while IFS= read -r -d '' f; do
  n=${f##*/}
  for s in "${skip[@]}"; do [ "$n" = "$s" ] && continue 2; done
  names+=("$f")
done < <(find "$dir" -mindepth 1 -maxdepth 1 ! -name 'user_de.*' -print0)

need=0
if [ ${#names[@]} -gt 0 ]; then need=$(du -skc -- "${names[@]}" | tail -1 | cut -f1); fi
free=$(df -Pk "$dir" | awk 'NR==2 {print $4}')
echo "$me: $pkg: $((need / 1024)) MB to copy, $((free / 1024)) MB free"
[ "$need" -lt "$free" ] || die "not enough room"
[ "$dry" -eq 0 ] || exit 0

# Complete before it has its name: a4l looks for user_de only.
new=$(mktemp -d "$dir/user_de.XXXXXX")  # 0700
trap 'rm -rf -- "$new"' EXIT
if [ ${#names[@]} -gt 0 ]; then cp -a --reflink=auto -- "${names[@]}" "$new/"; fi
sync -f "$new"
mv -T -- "$new" "$dir/user_de"
trap - EXIT
echo "$me: $pkg has two storages now"
