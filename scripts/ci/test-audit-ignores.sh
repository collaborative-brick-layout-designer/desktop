#!/usr/bin/env bash
# scripts/ci/audit-ignores.py: an ignored advisory comes back on its date.
set -euo pipefail
cd "$(dirname "$0")/../.."
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
fail=0
is() { # what, expected, got
    if [ "$2" = "$3" ]; then echo "ok: $1"; else echo "FAILED: $1: expected '$2', got '$3'"; fail=1; fi
}
cat > "$work/list.toml" <<'T'
[[IgnoredVulns]]
id = "RUSTSEC-2000-0001"
ignoreUntil = 2027-03-01
reason = "first"

[[IgnoredVulns]]
id = "RUSTSEC-2000-0002"
ignoreUntil = 2028-01-01
reason = "second"
T
on() { python3 scripts/ci/audit-ignores.py --today "$1" "$work/list.toml" | paste -sd' ' -; }
is "both before their dates" "--ignore RUSTSEC-2000-0001 --ignore RUSTSEC-2000-0002" "$(on 2027-02-28)"
is "reported again on the date" "--ignore RUSTSEC-2000-0002" "$(on 2027-03-01)"
is "date passed for all" "" "$(on 2028-06-01)"
printf '[[IgnoredVulns]]\nid = "RUSTSEC-2000-0003"\n' > "$work/list.toml"
if on 2027-01-01 2>/dev/null; then echo "FAILED: an entry without a date is accepted"; fail=1; else echo "ok: an entry without a date is refused"; fi
# The list we ship can be read.
python3 scripts/ci/audit-ignores.py >/dev/null || fail=1
exit $fail
