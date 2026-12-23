#!/usr/bin/env bash
# What CI's quick checks fail on, here, before you push: commit messages and
# the translations (every string in the source is in every .ts file). About
# ten seconds. With --lint also clang-tidy on the lines you changed
# (scripts/lint.sh: minutes the first time, then only what changed).
#
#   scripts/check-push.sh [--lint] [base ref, default origin/main]
#
# scripts/hooks/pre-push runs it, once you turn the hooks on:
#   git config core.hooksPath scripts/hooks
set -uo pipefail
cd "$(git rev-parse --show-toplevel)" || exit 2
lint=
[ "${1:-}" = --lint ] && { lint=1; shift; }
base=${1:-origin/main}
status=0
git rev-parse --verify --quiet "$base^{commit}" >/dev/null || {
    echo "No such base to compare with: $base (try: git fetch origin)" >&2; exit 2; }

echo "== files this branch changes against $base (is one of them not yours?)"
git diff --stat "$base"...HEAD

echo "== commit messages since $base"
bad=$(git log --no-merges --format='%h %s' "$base..HEAD" |
    grep -vE '^[0-9a-f]+ (feat|fix|docs|style|refactor|perf|test|build|ci|chore|revert)(\(.+\))?!?: .+')
if [ -n "$bad" ]; then
    printf '%s\n   not type(scope): subject\n' "$bad"
    status=1
fi

echo "== translations match the source"
python3 scripts/ci/check-translations.py || status=1

if [ -n "$lint" ]; then
    scripts/lint.sh "$base" || status=1
elif ! git diff --quiet "$base"...HEAD -- src; then
    echo "== src/ changed: scripts/check-push.sh --lint also runs clang-tidy on your lines, as CI does"
fi

[ $status = 0 ] && echo "Ready to push." || echo "Fix the above before you push: CI fails on it."
exit $status
