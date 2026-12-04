#!/usr/bin/env python3
"""Guard the REST session contract against regressions.

The access token belongs in the optional envelope `session` object. It must
never be written into endpoint `data`, and clients must never read `data.token`.
"""
from __future__ import annotations

import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FORBIDDEN = {
    "server": ('data["token"]', "new_token"),
    "client/src": ("data.token", "data?.token"),
}
SUFFIXES = {
    "server": (".cpp", ".hpp"),
    "client/src": (".ts", ".svelte"),
}


def main() -> int:
    """Scan source trees for legacy token transport patterns."""
    failures: list[str] = []
    for tree, needles in FORBIDDEN.items():
        base = ROOT / tree
        for path in base.rglob("*"):
            if path.suffix not in SUFFIXES[tree] or not path.is_file():
                continue
            try:
                text = path.read_text(encoding="utf-8")
            except OSError as error:
                failures.append(f"{path}: cannot read: {error}")
                continue
            for needle in needles:
                if needle in text:
                    failures.append(f"{path}: forbidden session-contract pattern {needle!r}")
    if failures:
        for failure in failures:
            print(f"error: {failure}", file=sys.stderr)
        return 1
    print("API contract check: PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
