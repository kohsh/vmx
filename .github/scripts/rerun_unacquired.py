#!/usr/bin/env python3
"""Reruns a finished CI run's jobs if GitHub never gave one of them a runner.

GitHub cancels a job it can't place on a hosted runner ("The job was not
acquired by Runner of type hosted even after multiple attempts"), which
happens when its macOS arm64 runners run short. Those jobs never ran, so
rerunning them loses nothing. A job cancelled for any other reason (a newer
push superseded the run, someone cancelled it) or a job that failed is left
alone.

Usage (CI passes these from the workflow_run event):
  rerun_unacquired.py --repo OWNER/NAME --run ID [--max-attempts N] [--dry-run]

Needs the gh CLI with a token that may rerun workflows (actions: write).
"""
from __future__ import annotations

import argparse
import json
import subprocess
import sys

NOT_ACQUIRED = "was not acquired by Runner"


def gh(*args: str) -> str:
    return subprocess.run(["gh", *args], check=True, capture_output=True, text=True).stdout


def api(path: str) -> dict | list:
    return json.loads(gh("api", path))


def unacquired_jobs(repo: str, run: dict) -> list[str]:
    """The names of the run's latest-attempt jobs that never got a runner."""
    attempt = run["run_attempt"]
    jobs = api(f"repos/{repo}/actions/runs/{run['id']}/attempts/{attempt}/jobs?per_page=100")["jobs"]
    names = []
    for job in jobs:
        if job["conclusion"] != "cancelled" or job.get("steps"):
            continue
        notes = api(f"repos/{repo}/check-runs/{job['id']}/annotations")
        if any(NOT_ACQUIRED in (n.get("message") or "") for n in notes):
            names.append(job["name"])
    return names


def superseded(repo: str, run: dict) -> bool:
    """True if the run is for a pull request whose head has moved on."""
    if run["event"] != "pull_request":
        return False
    for pr in run.get("pull_requests") or []:
        head = api(f"repos/{repo}/pulls/{pr['number']}")["head"]["sha"]
        if head != run["head_sha"]:
            return True
    return False


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--repo", required=True)
    parser.add_argument("--run", required=True)
    parser.add_argument("--max-attempts", type=int, default=3,
                        help="don't rerun a run already on this attempt (default 3)")
    parser.add_argument("--dry-run", action="store_true", help="say what would happen, rerun nothing")
    args = parser.parse_args()

    run = api(f"repos/{args.repo}/actions/runs/{args.run}")
    label = f"{run['name']} #{run['run_number']} (attempt {run['run_attempt']})"
    names = unacquired_jobs(args.repo, run)
    if not names:
        print(f"{label}: every job got a runner; nothing to rerun.")
        return 0
    print(f"{label}: never got a runner: {', '.join(names)}")
    if run["run_attempt"] >= args.max_attempts:
        print(f"Already on attempt {run['run_attempt']} of {args.max_attempts}; not rerunning.")
        return 0
    if superseded(args.repo, run):
        print("The pull request has a newer commit; not rerunning.")
        return 0
    if args.dry_run:
        print("Dry run: would rerun the failed and cancelled jobs.")
        return 0
    gh("run", "rerun", str(args.run), "--failed", "-R", args.repo)
    print("Rerunning the failed and cancelled jobs.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
