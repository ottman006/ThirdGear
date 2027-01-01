#!/bin/sh
# The text of a release: notes.sh 1.2 ThirdGear.AppImage. What is new comes from CHANGELOG-Linux.txt.
set -eu
here=$(cd "$(dirname "$0")/../.." && pwd)
new=$(awk -v v="$1" '/^ThirdGear, version /{on = ($3 == v); next} /^NFS3 Linux, version /{on = 0} on' "$here/CHANGELOG-Linux.txt")
[ -n "$new" ] || { echo "CHANGELOG-Linux.txt has no part that starts with: ThirdGear, version $1" >&2; exit 1; }
cat "$here/docs/release/RELEASE-Linux.md"
printf '\n## What is new\n\n```\n%s\n```\n\nSHA-256 of ThirdGear.AppImage: `%s`\n' "$new" "$(sha256sum "$2" | cut -c1-64)"
