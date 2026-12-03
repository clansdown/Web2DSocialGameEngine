#!/usr/bin/env python3
"""Validate the client PWA manifest, shell metadata, and generated icons.

This is the Pages release gate. It intentionally does not validate the service
worker or HTTP cache headers; those are checked by check_pages_headers.sh.

Usage:
    python3 tools/check_pwa.py
    python3 tools/check_pwa.py --root client/public --index client/index.html
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path
from typing import Final

from PIL import Image

DISPLAY_VALUES: Final[set[str]] = {"standalone", "fullscreen", "minimal-ui"}
REQUIRED_ICON_SIZES: Final[tuple[tuple[str, str], ...]] = (
    ("192x192", "any"),
    ("512x512", "any"),
    ("512x512", "maskable"),
)


def parse_size(value: object) -> tuple[int, int] | None:
    """Parse a manifest `sizes` value such as ``192x192``."""
    if not isinstance(value, str):
        return None
    match = re.fullmatch(r"(\d+)x(\d+)", value.strip())
    if match is None:
        return None
    return int(match.group(1)), int(match.group(2))


def icon_path_for_src(root: Path, src: object) -> Path | None:
    """Resolve a same-origin manifest icon path under the checked root."""
    if not isinstance(src, str) or not src.strip():
        return None
    if re.match(r"^[a-z][a-z0-9+.-]*:", src, re.IGNORECASE) or src.startswith("//"):
        return None
    relative = src.lstrip("/")
    resolved_root = root.resolve()
    path = (resolved_root / relative).resolve()
    if not path.is_relative_to(resolved_root):
        return None
    return path


def check_png(path: Path, expected_width: int, expected_height: int) -> str | None:
    """Return an error string when a PNG is missing or has the wrong size."""
    if not path.is_file():
        return f"missing icon: {path}"
    try:
        with Image.open(path) as image:
            width, height = image.size
    except OSError as error:
        return f"cannot read icon {path}: {error}"
    if (width, height) != (expected_width, expected_height):
        return (
            f"icon {path} is {width}x{height}, expected "
            f"{expected_width}x{expected_height}"
        )
    return None


def check_manifest(root: Path) -> list[str]:
    """Validate manifest fields and icon files."""
    errors: list[str] = []
    manifest_path = root / "manifest.webmanifest"
    if not manifest_path.is_file():
        return [f"missing manifest: {manifest_path}"]
    try:
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as error:
        return [f"cannot read manifest {manifest_path}: {error}"]
    if not isinstance(manifest, dict):
        return [f"manifest {manifest_path} must be a JSON object"]

    name = manifest.get("name")
    short_name = manifest.get("short_name")
    if not isinstance(name, str) or not name.strip():
        errors.append("manifest.name must be a non-empty string")
    if not isinstance(short_name, str) or not short_name.strip():
        errors.append("manifest.short_name must be a non-empty string")
    if manifest.get("start_url") != "/":
        errors.append("manifest.start_url must be /")
    if manifest.get("scope") != "/":
        errors.append("manifest.scope must be /")
    if manifest.get("display") not in DISPLAY_VALUES:
        errors.append(
            "manifest.display must be standalone, fullscreen, or minimal-ui"
        )
    if manifest.get("prefer_related_applications") not in (None, False):
        errors.append("manifest.prefer_related_applications must be false or absent")

    icons = manifest.get("icons")
    if not isinstance(icons, list) or not icons:
        errors.append("manifest.icons must be a non-empty array")
        icons = []

    for expected_size, expected_purpose in REQUIRED_ICON_SIZES:
        matched = False
        for entry in icons:
            if not isinstance(entry, dict):
                continue
            sizes = parse_size(entry.get("sizes"))
            purpose_value = entry.get("purpose")
            purposes = (
                purpose_value.split()
                if isinstance(purpose_value, str)
                else ["any"]
            )
            if sizes is None:
                continue
            expected = parse_size(expected_size)
            if sizes != expected or expected_purpose not in purposes:
                continue
            image_type = entry.get("type")
            if image_type not in (None, "image/png"):
                continue
            path = icon_path_for_src(root, entry.get("src"))
            if path is None:
                errors.append(
                    f"manifest icon {entry.get('src')!r} is not a same-origin path"
                )
                continue
            size_error = check_png(path, expected[0], expected[1])
            if size_error:
                errors.append(size_error)
                continue
            matched = True
            break
        if not matched:
            errors.append(
                f"manifest is missing a {expected_size} purpose={expected_purpose} "
                "PNG icon"
            )

    apple_touch = root / "icons" / "apple-touch-icon.png"
    apple_error = check_png(apple_touch, 180, 180)
    if apple_error:
        errors.append(apple_error)
    favicon = root / "icons" / "favicon.ico"
    if not favicon.is_file():
        errors.append(f"missing favicon: {favicon}")
    favicon_32 = root / "icons" / "favicon-32.png"
    favicon_error = check_png(favicon_32, 32, 32)
    if favicon_error:
        errors.append(favicon_error)
    return errors


def check_index(index_path: Path) -> list[str]:
    """Validate the manifest and install metadata in the shell HTML."""
    if not index_path.is_file():
        return [f"missing index.html: {index_path} (pass --index when checking client/public)"]
    try:
        index = index_path.read_text(encoding="utf-8")
    except OSError as error:
        return [f"cannot read {index_path}: {error}"]

    errors: list[str] = []
    if not re.search(r'<link\b[^>]*\brel=["\']manifest["\']', index, re.IGNORECASE):
        errors.append("index.html is missing <link rel=\"manifest\">")
    if "/manifest.webmanifest" not in index:
        errors.append("index.html does not reference /manifest.webmanifest")
    if not re.search(
        r'<link\b[^>]*\brel=["\']apple-touch-icon["\']', index, re.IGNORECASE
    ):
        errors.append("index.html is missing <link rel=\"apple-touch-icon\">")
    if "/icons/apple-touch-icon.png" not in index:
        errors.append("index.html does not reference /icons/apple-touch-icon.png")
    if not re.search(
        r'<meta\b[^>]*\bname=["\']theme-color["\']', index, re.IGNORECASE
    ):
        errors.append("index.html is missing <meta name=\"theme-color\">")
    if not re.search(
        r'<meta\b[^>]*\bname=["\']apple-mobile-web-app-capable["\']'
        r'[^>]*\bcontent=["\']yes["\']',
        index,
        re.IGNORECASE,
    ):
        errors.append(
            "index.html is missing apple-mobile-web-app-capable=yes"
        )
    return errors


def parse_args() -> argparse.Namespace:
    """Parse command-line options."""
    parser = argparse.ArgumentParser(
        description="Validate the Ravenest PWA manifest and generated icons",
    )
    parser.add_argument(
        "--root",
        type=Path,
        default=Path("client/dist"),
        help="directory containing manifest.webmanifest and icons/ "
        "(default: client/dist)",
    )
    parser.add_argument(
        "--index",
        type=Path,
        default=None,
        help="shell index.html (default: <root>/index.html)",
    )
    parser.add_argument(
        "--quiet",
        action="store_true",
        help="only print errors and the final success line",
    )
    return parser.parse_args()


def main() -> int:
    """Validate the PWA shell and return a process exit code."""
    args = parse_args()
    index_path = args.index if args.index is not None else args.root / "index.html"
    errors = check_manifest(args.root) + check_index(index_path)
    if errors:
        for error in errors:
            print(f"error: {error}", file=sys.stderr)
        print(
            "regenerate icons with: "
            f"python3 tools/generate_pwa_icons.py --source "
            f"game/images/ui/pwa_icon_1600x1600.webp "
            f"--output {args.root / 'icons'}",
            file=sys.stderr,
        )
        return 1
    if not args.quiet:
        print(f"PWA check: PASS ({args.root})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
