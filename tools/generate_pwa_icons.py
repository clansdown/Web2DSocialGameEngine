#!/usr/bin/env python3
"""Generate the client PWA and favicon icon set from one source image.

The source artwork lives under the gitignored game content tree. Generated
icons are written into a gitignored client directory so binary sizes never need
to be committed. The Pages install stage runs this before the client build and
again into client/dist so --skip-build still publishes a complete manifest.

Usage:
    python3 tools/generate_pwa_icons.py
    python3 tools/generate_pwa_icons.py --source PATH --output DIR --dry-run
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass
from pathlib import Path
from typing import Final

from PIL import Image, ImageOps

DEFAULT_SOURCE: Final[Path] = Path("game/images/ui/pwa_icon_1600x1600.webp")
DEFAULT_OUTPUT: Final[Path] = Path("client/public/icons")
BACKGROUND_COLOR: Final[tuple[int, int, int]] = (0, 0, 0)
MASKABLE_CONTENT_FRACTION: Final[float] = 0.80
FAVICON_SIZES: Final[tuple[int, ...]] = (16, 32, 48, 64)


@dataclass(frozen=True)
class icon_output:
    """One generated square icon and its content scale."""

    filename: str
    size: int
    content_fraction: float


ICON_OUTPUTS: Final[tuple[icon_output, ...]] = (
    icon_output("icon-192.png", 192, 1.0),
    icon_output("icon-512.png", 512, 1.0),
    icon_output("icon-maskable-512.png", 512, MASKABLE_CONTENT_FRACTION),
    icon_output("apple-touch-icon.png", 180, 1.0),
    icon_output("favicon-32.png", 32, 1.0),
)


def load_source_image(source_path: Path) -> Image.Image:
    """Load and center-crop the source artwork to a square RGB image."""
    if not source_path.is_file():
        raise SystemExit(f"PWA icon source not found: {source_path}")
    try:
        with Image.open(source_path) as source:
            rgb = source.convert("RGB")
            return ImageOps.fit(
                rgb,
                (max(rgb.width, rgb.height),) * 2,
                method=Image.Resampling.LANCZOS,
                centering=(0.5, 0.5),
            )
    except OSError as error:
        raise SystemExit(f"Cannot read PWA icon source {source_path}: {error}") from error


def render_icon(
    source: Image.Image, size: int, content_fraction: float
) -> Image.Image:
    """Render one square icon on an opaque black background."""
    canvas = Image.new("RGB", (size, size), BACKGROUND_COLOR)
    content_size = max(1, round(size * content_fraction))
    content = source.resize(
        (content_size, content_size), Image.Resampling.LANCZOS
    )
    offset = ((size - content_size) // 2, (size - content_size) // 2)
    canvas.paste(content, offset)
    return canvas


def write_png(image: Image.Image, output_path: Path) -> None:
    """Write one PNG icon."""
    image.save(output_path, format="PNG", optimize=True)


def write_favicon(source: Image.Image, output_path: Path) -> None:
    """Write a multi-size ICO favicon from the source artwork."""
    base = render_icon(source, max(FAVICON_SIZES), 1.0)
    base.save(output_path, format="ICO", sizes=[(size, size) for size in FAVICON_SIZES])


def generate_pwa_icons(source_path: Path, output_dir: Path) -> list[Path]:
    """Generate every PWA/favicon output and return the written paths."""
    source = load_source_image(source_path)
    output_dir.mkdir(parents=True, exist_ok=True)
    written: list[Path] = []
    for specification in ICON_OUTPUTS:
        output_path = output_dir / specification.filename
        write_png(
            render_icon(source, specification.size, specification.content_fraction),
            output_path,
        )
        written.append(output_path)
    favicon_path = output_dir / "favicon.ico"
    write_favicon(source, favicon_path)
    written.append(favicon_path)
    return written


def parse_args() -> argparse.Namespace:
    """Parse command-line options."""
    parser = argparse.ArgumentParser(
        description="Generate the Ravenest PWA and favicon icon set",
    )
    parser.add_argument(
        "--source",
        type=Path,
        default=DEFAULT_SOURCE,
        help=f"source artwork (default: {DEFAULT_SOURCE})",
    )
    parser.add_argument(
        "--output",
        type=Path,
        default=DEFAULT_OUTPUT,
        help=f"output directory (default: {DEFAULT_OUTPUT})",
    )
    parser.add_argument(
        "--dry-run",
        action="store_true",
        help="validate the source and print planned outputs without writing",
    )
    return parser.parse_args()


def main() -> int:
    """Run the generator."""
    args = parse_args()
    if args.dry_run:
        load_source_image(args.source)
        for specification in ICON_OUTPUTS:
            print(args.output / specification.filename)
        print(args.output / "favicon.ico")
        return 0
    try:
        written = generate_pwa_icons(args.source, args.output)
    except OSError as error:
        print(f"error: {error}")
        return 1
    for output_path in written:
        print(output_path)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
