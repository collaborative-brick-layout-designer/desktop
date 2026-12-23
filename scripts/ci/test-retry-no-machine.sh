#!/usr/bin/env bash
# The rule by which .github/workflows/retry-no-machine.yml asks for a run's
# jobs again (its DECIDE), on saved run data: scripts/ci/fixtures/no-machine/,
# from real runs of December 2026, each with what the rule must say.
set -euo pipefail
cd "$(dirname "$0")/../.."
rule=$(python3 -c 'import yaml; print(yaml.safe_load(open(".github/workflows/retry-no-machine.yml"))["jobs"]["retry"]["env"]["DECIDE"])')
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
