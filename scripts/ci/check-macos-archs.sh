#!/usr/bin/env bash
# Every binary in the macOS app (its own, Qt's frameworks and plugins) is
# universal: arm64 for Apple silicon and x86_64 for Intel. The build runs on
# an Intel machine, so its tests can't notice a missing arm64 half.
#
#   scripts/ci/check-macos-archs.sh <app bundle>
set -euo pipefail
app=$1
count=0
bad=0
while IFS= read -r file; do
    file -b "$file" | grep -q Mach-O || continue
    count=$((count + 1))
    archs=" $(lipo -archs "$file") "
    for arch in arm64 x86_64; do
        if [[ $archs != *" $arch "* ]]; then
            echo "::error::$file has no $arch (it has:$archs)"
            bad=1
        fi
    done
done < <(find "$app" -type f)
[ "$count" -gt 0 ] || { echo "::error::No binaries in $app"; exit 1; }
[ "$bad" = 0 ] || exit 1
echo "$count binaries, each arm64 and x86_64"
