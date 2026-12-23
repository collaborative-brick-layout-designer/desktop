#!/usr/bin/env bash
# The rule by which .github/workflows/retry-no-machine.yml asks for a run's
# jobs again (its DECIDE), on saved run data: scripts/ci/fixtures/no-machine/,
# from real runs of December 2026, each with what the rule must say.
set -euo pipefail
cd "$(dirname "$0")/../.."
# The lines under "DECIDE: |" (its own indentation; CI's Python has no yaml module).
rule=$(awk '/^ +DECIDE: \|$/ { match($0, /^ +/); at = RLENGTH; on = 1; next }
            on && NF { match($0, /^ +/); if (RLENGTH <= at) exit }
            on' .github/workflows/retry-no-machine.yml)
[ -n "$rule" ] || { echo "No DECIDE in retry-no-machine.yml"; exit 1; }
failed=0
for f in scripts/ci/fixtures/no-machine/*.json; do
    want=$(jq -r .expect "$f")
    got=$(jq -r --arg max 6 "$rule" "$f")
    if [ "$got" = "$want" ]; then echo "ok    $(basename "$f" .json): $got"; else
        echo "WRONG $(basename "$f" .json): \"$got\", not \"$want\""
        failed=1
    fi
done
exit $failed
