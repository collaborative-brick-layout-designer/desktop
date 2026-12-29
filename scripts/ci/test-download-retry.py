#!/usr/bin/env python3
"""The second try for the Qt and Rust downloads (.github/actions/).

Reads each action's steps and plays them by GitHub's rules for the few keys
they use (if, continue-on-error, outcome): the first try works; it fails and
the second works; both fail, so the job fails. Also: both tries are the same,
and no workflow installs either one past these actions.
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
ACTIONS = {"install-qt": "jurplel/install-qt-action@", "rust-toolchain": "dtolnay/rust-toolchain@"}
# (CI's Python has no yaml module: the files are read line by line.)
SECOND_IF = "steps.first.outcome == 'failure'"
failed = []


def check(ok, what):
    print(("ok    " if ok else "WRONG ") + what)
    if not ok:
        failed.append(what)


def steps_of(text):
    body = text.split("\n  steps:\n", 1)[1]
    steps = []
    for block in re.split(r"(?m)^    - ", body)[1:]:
        lines = ["      " + block.split("\n", 1)[0]] + block.split("\n")[1:]
        step, key = {}, None
        for line in lines:
            if not line.strip() or line.strip().startswith("#"):
                continue
            m = re.match(r"      ([\w-]+):\s*(.*)$", line)
            if m:
                key = m.group(1)
                step[key] = m.group(2)
            else:
                step[key] += "\n" + line.strip()
        steps.append(step)
    return steps


def play(steps, results):
    """Runs the steps; `results` says how each try of the download ends.
    Returns (the job passes, the tries made)."""
    job_ok, outcomes, tries = True, {}, 0
    for step in steps:
        condition = step.get("if")
        if condition not in (None, SECOND_IF):
            raise SystemExit(f"A condition this test doesn't know: {condition}")
        # Without a status function, `if:` also means "nothing has failed".
        if not job_ok or (condition and outcomes.get("first") != "failure"):
            continue
        ok = True
        if "uses" in step:
            ok = results[tries]
            tries += 1
        if "id" in step:
            outcomes[step["id"]] = "success" if ok else "failure"
        if not ok and step.get("continue-on-error") != "true":
            job_ok = False
    return job_ok, tries


for name, action in ACTIONS.items():
    steps = steps_of((ROOT / ".github/actions" / name / "action.yml").read_text())
    tries = [s for s in steps if "uses" in s]
    check(len(tries) == 2 and all(s["uses"].startswith(action) for s in tries), f"{name}: two tries")
    check(tries[0]["uses"] == tries[-1]["uses"] and tries[0]["with"] == tries[-1]["with"],
          f"{name}: both tries are the same")
    check(play(steps, [True, False]) == (True, 1), f"{name}: the first try works, no second one")
    check(play(steps, [False, True]) == (True, 2), f"{name}: the first fails, the second works")
    check(play(steps, [False, False]) == (False, 2), f"{name}: both fail, the job fails")

for workflow in sorted((ROOT / ".github/workflows").glob("*.yml")):
    text = workflow.read_text()
    check(not any(action in text for action in ACTIONS.values()),
          f"{workflow.name}: Qt and Rust only through .github/actions")

sys.exit(1 if failed else 0)
