#!/usr/bin/env python3
"""Guard authenticated client API helpers against bypassing transparent refresh.

Every authenticated REST helper must route through `authenticatedPost`, which
refreshes an expired access token and retries the request. Public or
credential-in-body helpers may call `apiPost` directly.
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
API_TS = ROOT / "client" / "src" / "lib" / "api.ts"
CLIENT_SRC = ROOT / "client" / "src"
PUBLIC_API_HELPERS = frozenset({
    "loginRequest",
    "createAccountRequest",
    "getRegistrationConfigRequest",
    "getTextsRequest",
    "getUITexturesRequest",
})
ALLOWED_ENDPOINTS = frozenset({
    "login",
    "createAccount",
    "getRegistrationConfig",
    "getTexts",
    "getUITextures",
})
FORBIDDEN_AUTH_SIGNATURES = (
    re.compile(r"\bauth\s*:\s*\{\s*username\s*:\s*string\s*;\s*token\s*:\s*string\s*\}"),
    re.compile(
        r"\{\s*username\s*:\s*[A-Za-z_][A-Za-z0-9_.]*\.username\s*,"
        r"\s*token\s*:\s*[A-Za-z_][A-Za-z0-9_.]*\.token\s*\}"
    ),
)
APIPOST_CALL = re.compile(r"\bapiPost(?:<[^>]*>)?\(\s*([^,\n]+)")


def scan_api_ts(path: Path) -> list[str]:
    """Checks api.ts for direct apiPost calls outside the allowlist."""
    failures: list[str] = []
    text = path.read_text(encoding="utf-8")

    for pattern in FORBIDDEN_AUTH_SIGNATURES:
        for match in pattern.finditer(text):
            line = text.count("\n", 0, match.start()) + 1
            failures.append(
                f"{path}:{line}: legacy token-snapshot auth signature is not allowed"
            )

    for match in APIPOST_CALL.finditer(text):
        line_start = text.rfind("\n", 0, match.start()) + 1
        line_text = text[line_start:text.find("\n", match.start())]
        if "function apiPost" in line_text:
            continue
        first_argument = match.group(1).strip()
        if first_argument in {"endpoint", "endpoint: string"}:
            continue
        endpoint_match = re.fullmatch(r"['\"]([A-Za-z0-9_]+)['\"]", first_argument)
        if endpoint_match and endpoint_match.group(1) in ALLOWED_ENDPOINTS:
            continue
        line = text.count("\n", 0, match.start()) + 1
        failures.append(
            f"{path}:{line}: apiPost must not be called directly with {first_argument!r}; "
            "use authenticatedPost"
        )
    return failures


def scan_client_tree(root: Path) -> list[str]:
    """Checks that no client file outside api.ts calls apiPost directly."""
    failures: list[str] = []
    for path in root.rglob("*"):
        if not path.is_file() or path.suffix not in {".ts", ".svelte"}:
            continue
        if path.resolve() == API_TS.resolve():
            continue
        text = path.read_text(encoding="utf-8")
        for match in re.finditer(r"\bapiPost(?:<[^>]*>)?\(", text):
            line = text.count("\n", 0, match.start()) + 1
            failures.append(
                f"{path}:{line}: direct apiPost call outside api.ts; use authenticatedPost"
            )
    return failures


def main() -> int:
    """Runs the authenticated API helper scan and prints the result."""
    if not API_TS.is_file():
        print(f"error: API module not found at {API_TS}", file=sys.stderr)
        return 1
    failures = scan_api_ts(API_TS) + scan_client_tree(CLIENT_SRC)
    if failures:
        for failure in failures:
            print(f"error: {failure}", file=sys.stderr)
        return 1
    print("authenticated_api_check: PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
