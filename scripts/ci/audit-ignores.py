#!/usr/bin/env python3
"""The advisories third_party/yrs/osv-scanner.toml ignores today, for cargo audit.

    scripts/ci/audit-ignores.py [--today YYYY-MM-DD] [osv-scanner.toml]

Prints "--ignore <id>" for each entry that hasn't reached its ignoreUntil
date, so OSV-Scanner and the weekly drift check (drift.sh) follow one list.
From that date on, the advisory is reported again. An entry without a date,
which OSV-Scanner would ignore forever, is an error.
"""

from __future__ import annotations

import argparse
import datetime
import sys
import tomllib
from pathlib import Path

LIST = Path(__file__).resolve().parents[2] / "third_party/yrs/osv-scanner.toml"


def ignored(text: str, today: datetime.date) -> list[str]:
    ids = []
    for entry in tomllib.loads(text).get("IgnoredVulns", []):
        until = entry.get("ignoreUntil")
        if isinstance(until, datetime.datetime):
            until = until.date()
        if not isinstance(until, datetime.date):
            raise SystemExit(f'{entry.get("id")}: no ignoreUntil date')
        if today < until:
            ids.append(entry["id"])
    return ids


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--today", type=datetime.date.fromisoformat,
                    default=datetime.datetime.now(datetime.timezone.utc).date())
    ap.add_argument("list", nargs="?", type=Path, default=LIST)
    args = ap.parse_args()
    for i in ignored(args.list.read_text(encoding="utf-8"), args.today):
        sys.stdout.write(f"--ignore {i}\n")


if __name__ == "__main__":
    main()
