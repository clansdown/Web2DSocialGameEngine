#!/usr/bin/env python3
"""
Tower Defense general wave-template progression + spawn-point checker.

Verifies `game/config/tower_defense/wave_templates.json` (difficulty template
"1") against the easy-template wave design rules:

- interval floors per mob (no group may spawn faster than its mob floor);
- frozen wave 1 / wave 2 / accepted wave 3 canonical snapshots;
- wave-relative low-level classification: great_wolf becomes low-level on
  wave 4, boar on wave 6, and matted_wolf on wave 8 (boar fan-out required
  from wave 5);
- expected first appearance waves (matted_wolf W4, triboar W6, dire_wolf W7;
  each continues through W13) and continuity, with no fixed introduction
  spacing floor;
- grouping rules: multi-mob groups are allowed from wave 5 and may only use
  the wave's low-level pool; non-low-level heavies remain solo groups;
- W5+ every group containing a low-level mob uses `spawn_point_mode: "each"`
  or declares an explicit `spawn_point` (boar required from W5);
- explicit `spawn_point` pinning (1-based clamped numeric, first/last/
  shortest/longest) on modeled Great Wolf map layouts;
- `spawn_point_mode: "each"` expansion with independently sampled per-lane
  count/delay/spawn times (each inter-spawn gap is an independent draw) and
  biased least-used spawn-point allocation;
- bounty cap saturation: W4+ nominal wave bounty must reach the per-wave cap
  (1000) on every modeled spawn-point count, using the conservative minimum
  over random ranges; nominal bounty above the cap is fine and expected;
- low-level variety: every low-level pool mob appears, multi-mob candidate
  groups are used, and tougher wave-relative low-level mobs appear in at least
  as many distinct template groups as weaker ones;
- overlapping tier tracks (W5+): near-continuous wolves, great wolves starting
  shortly after wolves and matching their presence, boars arriving a little
  later and overlapping both, sustained wolf/great_wolf/boar triad, and
  multiple low-level types concurrently;
- matted_wolf promotion (W8+): large spawned volume across the wave while
  respecting the per-mob interval floor;
- W5-W13 cadence ladder: W5 great_wolf groups 1150-1250 ms and boars
  1450-1550 ms; W6+ single-mob great_wolf/boar streams obey their per-wave
  caps; W5-W13 expanded midpoint spawn rate strictly rises every wave;
- W5-W13 heavy-window support: great_wolf and boar each cover >=95% of the
  first-to-last heavy spawn window with no effective-alive gap >2 s;
- modeled run arrivals: worst-case start/count plus a normal sum of uniform
  interval draws (two-sigma last arrival); wave duration/tails use the modeled
  two-sigma arrival instead of maximum intervals;
- W6-W13 retune contract: 85-95 s modeled duration; W6 matted_wolf starts 8-12 s in
  and sustains most of the wave; W6 triboar total 6-8 with first spawn 20-30 s
  and no `"each"`; W7 triboar total >=30 with no `"each"`; W8+ has at least
  one `"each"` triboar group with strictly rising totals; W7+ first dire_wolf
  spawn bounds lie in 20-30 s (W10 allows 12-30 s for its earlier runs) and
  W8+ dire_wolf totals strictly escalate;
  no duplicate mixed low-level group signatures within a W6+ wave;
- effective-lifetime heuristic (half the reference crossing path to represent
  reaching the kill zone) for support/board-presence/coverage checks;
- sampled composite support, low-level lane concurrency on distinct spawn
  points, pacing (spawn gaps, first non-rat, rat-only stretches), wave 3's
  trailing rat-only check, modeled trailing single-type/low-tier tails from
  wave 4, low-diversity lull checks
  (effective-alive stretches with fewer than 2 or fewer than 3 distinct mob
  types must stay <=3s for waves 3-13), no top-tier-only board seconds, heavy
  spawn margin, and per-spawn-point low-level spawn coverage;
- report-only density diagnostics (`Cnt/s`) and expanded tri-boar/dire-wolf
  minimum totals per layout plus heavy-window support coverage/gap columns;
- modeled arrival summary columns (`ArrMean`, `Arr2s`, `Gov`, `Tail2s`) and
  optional per-run arrival detail via `--runs`.

Board lifetime is approximated with a reference path length of 2000 px
(within the 1828-4045 px routes of the Great Wolf Marche maps) so support is
required even on the shorter routes; effective alive time is half that crossing
time because earlier runs are normally killed before reaching the exit.

Usage:
    python3 tools/td_wave_progression_check.py [--samples N] [--template-path FILE]
        [--summary | --errors-only] [--runs]

`--summary` prints one compact modeled-arrival row per wave plus failures and
defaults to one sample; `--errors-only` prints only failures/pass; `--status`
prints one OK/FAIL line per wave plus a global line; `--wave N` prints a
grouped human-friendly issue summary and simulates only wave N; `--runs` adds
per-run arrival detail (and cannot be combined with the filtered modes).

Exits 0 on success, 1 on any invariant breach.
"""

from __future__ import annotations

import argparse
import bisect
import hashlib
import json
import math
import random
import re
import sys
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Iterable

REPO_ROOT: Path = Path(__file__).resolve().parent.parent
WAVE_TEMPLATE_PATH: Path = (
    REPO_ROOT / "game" / "config" / "tower_defense" / "wave_templates.json"
)
MOBS_PATH: Path = REPO_ROOT / "game" / "config" / "tower_defense" / "mobs.json"
MINI_GAMES_PATH: Path = REPO_ROOT / "game" / "config" / "mini_games.json"
MAPS_DIR: Path = REPO_ROOT / "game" / "config" / "tower_defense" / "maps"

DIFFICULTY_KEY: str = "1"
WAVE_COUNT: int = 13
REFERENCE_PATH_PX: float = 2000.0
KILL_ZONE_PATH_FRACTION: float = 0.5
DEFAULT_SAMPLES: int = 2000
BOUNTY_CAP: float = 1000.0

# Pacing / coverage thresholds.
MAX_FIRST_START_S: float = 2.0
MAX_SPAWN_GAP_S: float = 3.0
MAX_FIRST_NONRAT_S: float = 20.0
MAX_RAT_ONLY_S: float = 15.0
MAX_TRAILING_RAT_ONLY_S: float = 3.0
MAX_TRAILING_SINGLE_TYPE_S: float = 3.0
MAX_TRAILING_LOW_TIER_ONLY_S: float = 3.0
MAX_SINGLE_TYPE_LULL_S: float = 3.0
MAX_LOW_DIVERSITY_LULL_S: float = 3.0
MAX_LOW_LEVEL_LANE_GAP_S: float = 8.0
MIN_HEAVY_MARGIN_S: float = 5.0
MIN_CONCURRENT_TYPES: int = 4
MIN_CONCURRENT_TYPE_S: float = 20.0
MIN_TRIAD_CONCURRENCY_S: float = 15.0

# Overlapping low-level track targets (W5+, matted from W8).
MIN_WOLF_COVERAGE: float = 0.90
MAX_WOLF_GAP_S: float = 2.0
MIN_GREAT_WOLF_COVERAGE: float = 0.80
MAX_GREAT_WOLF_GAP_S: float = 3.0
MAX_GREAT_START_AFTER_WOLF_S: float = 5.0
MIN_GREAT_WOLF_COUNT_RATIO: float = 0.80
MIN_BOAR_COVERAGE: float = 0.65
MAX_BOAR_GAP_S: float = 3.5
MAX_BOAR_START_AFTER_WOLF_S: float = 12.0
MIN_TRIAD_COVERAGE_RATIO: float = 0.60
MIN_LOW_LEVEL_CONCURRENT_TYPES: int = 3
MIN_LOW_LEVEL_CONCURRENT_RATIO: float = 0.60
MIN_MATTED_COVERAGE: float = 0.65
MAX_MATTED_GAP_S: float = 4.0
MIN_MATTED_SPAWNED_BY_POINTS: dict[int, int] = {2: 50, 3: 75}
MIN_LOW_LEVEL_DISTINCT_GROUPS: int = 2
MIN_LOW_LEVEL_MIXED_GROUPS: int = 3

# W6-W13 retune contract.
RETUNE_FROM_WAVE: int = 6
# W5 cadence-ladder and duration contract.
CADENCE_FROM_WAVE: int = 5
DURATION_BAND_FROM_WAVE: int = 5
WAVE_DURATION_BAND_S: tuple[float, float] = (85.0, 95.0)
GREAT_WOLF_MAX_INTERVAL_MS_BY_WAVE: dict[int, int] = {
    5: 1200,
    6: 1200,
    7: 1170,
    8: 1140,
    9: 1100,
    10: 1060,
    11: 1020,
    12: 980,
    13: 940,
}
BOAR_MAX_INTERVAL_MS_BY_WAVE: dict[int, int] = {
    5: 1500,
    6: 1500,
    7: 1450,
    8: 1400,
    9: 1350,
    10: 1300,
    11: 1250,
    12: 1180,
    13: 1100,
}
W5_GREAT_WOLF_INTERVAL_BAND_MS: tuple[int, int] = (1150, 1250)
W5_BOAR_INTERVAL_BAND_MS: tuple[int, int] = (1450, 1550)
MIN_SUPPORT_TRACK_COVERAGE: float = 0.95
MAX_SUPPORT_TRACK_GAP_S: float = 2.0
W6_MATTED_START_BAND_S: tuple[float, float] = (8.0, 12.0)
W6_MATTED_MIN_COVERAGE: float = 0.70
W6_MATTED_COVERAGE_END_RATIO: float = 0.75
W6_TRIBOAR_COUNT_BAND: tuple[int, int] = (6, 8)
HEAVY_START_WINDOW_S: tuple[float, float] = (20.0, 30.0)
# W10 dire-wolf runs were deliberately moved 10 s earlier.
DIRE_WOLF_START_OVERRIDES_S: dict[int, tuple[float, float]] = {
    10: (12.0, 30.0),
}
DIRE_WOLF_MIN_TOTAL_BY_WAVE: dict[int, int] = {
    8: 4,
    9: 6,
    10: 9,
    11: 13,
    12: 18,
    13: 24,
}

INTERVAL_FLOORS_MS: dict[str, int] = {
    "dire_rat": 650,
    "wolf": 800,
    "great_wolf": 550,
    "boar": 1000,
    "matted_wolf": 1200,
    "triboar": 2000,
    "dire_wolf": 3000,
}

EXPECTED_FROZEN_HASHES: dict[int, str] = {
    1: "6d1032d162b55ae30aa32120096ed5ae6f64872de52395c26652db59c2c384ef",
    2: "84d7b8f9efa1eb568d6948212450645dc50e3af25f25310758d090bfcf2d16e8",
    3: "b16315ac380b53dc0bc4f1d719661c139cec10c9d3dbacdb4eba29b392317daa",
}

# Low-level mobs appear from all spawn points and make up the regular mixed
# low-level streams once the wave reaches their "low-level from" wave.
# Great_wolf becomes low-level with matted_wolf's debut (W4), boar with
# triboar's debut (W6), and matted_wolf itself at W8 when it becomes a
# high-volume regular stream member.
LOW_LEVEL_FROM_WAVE: dict[str, int] = {
    "dire_rat": 1,
    "wolf": 1,
    "great_wolf": 4,
    "boar": 6,
    "matted_wolf": 8,
}

# Separate fan-out requirement: from wave 5 low-level groups must expand to
# every spawn point or declare an explicit spawn_point. Boar is required from
# wave 5 even though it joins the mixed low-level pool on wave 6.
EACH_REQUIRED_FROM_WAVE: dict[str, int] = {
    "dire_rat": 5,
    "wolf": 5,
    "great_wolf": 5,
    "boar": 5,
    "matted_wolf": 8,
}

EXPECTED_FIRST_WAVE: dict[str, int] = {
    "matted_wolf": 4,
    "triboar": 6,
    "dire_wolf": 7,
}

SUPPORT_REQUIRED_MOBS: frozenset[str] = frozenset(
    {"boar", "matted_wolf", "triboar", "dire_wolf"}
)
TRIAD_CONCURRENCY_MOBS: frozenset[str] = frozenset(
    {"wolf", "great_wolf", "boar"}
)


@dataclass(frozen=True)
class spawn_layout:
    layout_id: str
    point_count: int
    path_lengths_px: tuple[float | None, ...]
    shortest_index: int
    longest_index: int


@dataclass
class check_report:
    errors: list[str]
    wave_rows: dict[str, list[dict[str, Any]]]
    spawn_layouts: list[spawn_layout]
    arrival_models: dict[int, wave_arrival_model]
    sim_results: dict[str, dict[int, wave_sim_result]] = field(
        default_factory=dict
    )


@dataclass(frozen=True)
class run_arrival_model:
    group_index: int
    mobs: tuple[str, ...]
    mode: str
    start_max_s: float
    count_max: int
    interval_min_s: float
    interval_max_s: float
    interval_count: int
    mean_gap_s: float
    gap_variance_s2: float
    mean_last_s: float
    sigma_s: float
    two_sigma_last_s: float
    max_last_s: float


@dataclass(frozen=True)
class wave_arrival_model:
    runs: tuple[run_arrival_model, ...]
    governing: run_arrival_model | None
    latest_low_tier: run_arrival_model | None
    trailing_tail_s: float | None
    modeled_duration_s: float


@dataclass(frozen=True)
class lull_example:
    start_s: float
    end_s: float
    duration_s: float
    alive_mobs: tuple[str, ...]
    layout_id: str
    seed: int


@dataclass(frozen=True)
class spawn_support_example:
    time_s: float
    spawned_mob: str
    missing_support: tuple[str, ...]
    layout_id: str
    seed: int


@dataclass(frozen=True)
class low_level_stream_example:
    time_s: float
    spawned_mob: str
    active_streams: int
    required_streams: int
    layout_id: str
    seed: int


@dataclass(frozen=True)
class board_presence_example:
    start_s: float
    end_s: float
    duration_s: float
    alive_mobs: tuple[str, ...]
    layout_id: str
    seed: int


@dataclass(frozen=True)
class heavy_margin_example:
    last_heavy_time_s: float
    wave_end_s: float
    margin_s: float
    last_heavy_mob: str
    layout_id: str
    seed: int


@dataclass
class wave_sim_result:
    support_failures: int
    low_level_failures: int
    top_tier_only_seconds: float
    allocator_balance_failures: int
    max_gap_s: float
    max_first_start_s: float
    max_first_nonrat_s: float
    max_rat_only_s: float
    max_trailing_rat_only_s: float
    max_trailing_single_type_s: float
    max_trailing_low_tier_only_s: float
    max_single_type_lull_s: float
    max_low_diversity_lull_s: float
    max_low_level_lane_gap_s: float
    min_concurrent_type_s: float
    min_triad_concurrency_s: float
    min_heavy_margin_s: float | None
    min_wolf_coverage: float | None
    max_wolf_gap_s: float
    max_great_start_after_wolf_s: float | None
    min_great_coverage: float | None
    max_great_gap_s: float
    min_great_wolf_count_ratio: float | None
    max_boar_start_after_wolf_s: float | None
    min_boar_coverage: float | None
    max_boar_gap_s: float
    min_matted_coverage: float | None
    max_matted_gap_s: float
    min_w6_matted_coverage: float | None
    max_w6_matted_gap_s: float
    min_great_support_coverage: float | None
    max_great_support_gap_s: float
    min_boar_support_coverage: float | None
    max_boar_support_gap_s: float
    min_matted_spawned: int
    min_triad_coverage_ratio: float | None
    min_low_level_concurrent_ratio: float | None
    examples: list[str]
    single_type_lull_example: lull_example | None = None
    low_diversity_lull_example: lull_example | None = None
    support_failure_example: spawn_support_example | None = None
    low_level_failure_example: low_level_stream_example | None = None
    top_tier_only_example: board_presence_example | None = None
    heavy_margin_example: heavy_margin_example | None = None


def load_json(path: Path) -> dict[str, Any]:
    """Loads a JSON object file."""
    with path.open("r", encoding="utf-8") as handle:
        data = json.load(handle)
    if not isinstance(data, dict):
        raise ValueError(f"{path}: expected a JSON object")
    return data


def canonical_hash(value: Any) -> str:
    """Returns a stable SHA-256 hash of the canonical JSON encoding of value."""
    encoded = json.dumps(value, sort_keys=True, separators=(",", ":")).encode(
        "utf-8"
    )
    return hashlib.sha256(encoded).hexdigest()


def low_level_mobs_for_wave(wave_number: int) -> frozenset[str]:
    """Returns mob ids that are low-level on the given wave."""
    return frozenset(
        mob_id
        for mob_id, first_wave in LOW_LEVEL_FROM_WAVE.items()
        if wave_number >= first_wave
    )


def top_tier_mobs_for_wave(
    wave_number: int, valid_mobs: Iterable[str]
) -> frozenset[str]:
    """Returns mob ids that are not low-level on the given wave."""
    low_level = low_level_mobs_for_wave(wave_number)
    return frozenset(mob_id for mob_id in valid_mobs if mob_id not in low_level)


def group_mode(group: dict[str, Any]) -> str:
    """Returns "each" or "single" for a template group."""
    mode = group.get("spawn_point_mode", "single")
    return "each" if mode == "each" else "single"


def group_interval_floor_ok(group: dict[str, Any]) -> bool:
    """Returns whether a group's interval range respects every mob floor."""
    interval = group["interval_ms"]
    for mob_id in group["mobs"]:
        floor = INTERVAL_FLOORS_MS.get(mob_id)
        if floor is None:
            return False
        if int(interval["min"]) < floor or int(interval["max"]) < floor:
            return False
    return True


def group_has_valid_shape(group: Any) -> bool:
    """Returns whether a group entry has the expected template shape."""
    if not isinstance(group, dict):
        return False
    if "mobs" not in group:
        return "escalation" in group
    for key in ("mobs", "count", "interval_ms", "initial_delay_ms"):
        if key not in group:
            return False
    if not isinstance(group["mobs"], list) or not group["mobs"]:
        return False
    for range_key in ("count", "interval_ms", "initial_delay_ms"):
        value = group[range_key]
        if (
            not isinstance(value, dict)
            or "min" not in value
            or "max" not in value
        ):
            return False
    if "spawn_point_mode" in group:
        mode = group["spawn_point_mode"]
        if not isinstance(mode, str) or mode not in ("single", "each"):
            return False
    if "spawn_point" in group:
        if group.get("spawn_point_mode") == "each":
            return False
        selector = group["spawn_point"]
        if isinstance(selector, bool):
            return False
        if isinstance(selector, int):
            if selector < 1:
                return False
        elif not isinstance(selector, str) or selector not in (
            "first",
            "last",
            "shortest",
            "longest",
        ):
            return False
    return True


def group_spawn_selector(group: dict[str, Any]) -> tuple[str, int] | None:
    """Returns ("numeric", n) or (named, 0), or None for automatic."""
    if "spawn_point" not in group:
        return None
    selector = group["spawn_point"]
    if isinstance(selector, int) and not isinstance(selector, bool):
        return ("numeric", selector)
    return (str(selector), 0)


def board_route_length_px(
    spawn_point: dict[str, Any],
    path: dict[str, Any],
) -> float | None:
    """Returns the board-space polyline length for a spawn route."""
    waypoints = path.get("waypoints")
    if not isinstance(waypoints, list) or not waypoints:
        return None
    points: list[tuple[float, float]] = []
    spawn_x = spawn_point.get("x")
    spawn_y = spawn_point.get("y")
    if isinstance(spawn_x, (int, float)) and not isinstance(spawn_x, bool) \
            and isinstance(spawn_y, (int, float)) and not isinstance(spawn_y, bool):
        points.append((float(spawn_x), float(spawn_y)))
    for waypoint in waypoints:
        if not isinstance(waypoint, dict):
            return None
        x = waypoint.get("x")
        y = waypoint.get("y")
        if not isinstance(x, (int, float)) or isinstance(x, bool) \
                or not isinstance(y, (int, float)) or isinstance(y, bool):
            return None
        points.append((float(x), float(y)))
    if len(points) < 2:
        return None
    total = 0.0
    for i in range(1, len(points)):
        dx = (points[i][0] - points[i - 1][0]) * 1400.0
        dy = (points[i][1] - points[i - 1][1]) * 780.0
        total += (dx * dx + dy * dy) ** 0.5
    return total


def make_spawn_layout(
    layout_id: str,
    path_lengths: list[float | None],
) -> spawn_layout:
    """Builds a spawn layout with tie-broken shortest/longest indices."""
    valid = [
        (index, length)
        for index, length in enumerate(path_lengths)
        if length is not None
    ]
    if valid:
        shortest_index = min(valid, key=lambda item: (item[1], item[0]))[0]
        longest_index = max(valid, key=lambda item: (item[1], -item[0]))[0]
    else:
        shortest_index = 0 if path_lengths else -1
        longest_index = len(path_lengths) - 1 if path_lengths else -1
    return spawn_layout(
        layout_id=layout_id,
        point_count=len(path_lengths),
        path_lengths_px=tuple(path_lengths),
        shortest_index=shortest_index,
        longest_index=longest_index,
    )


def load_spawn_layouts() -> list[spawn_layout]:
    """Collects unique spawn-point layouts from Great Wolf Marche maps."""
    layouts: dict[tuple[int, int, int], spawn_layout] = {}
    try:
        mini_games = load_json(MINI_GAMES_PATH)
        tower_defense = mini_games.get("tower_defense", {})
        if isinstance(tower_defense, dict):
            for level in tower_defense.get("baron_levels", []):
                if not isinstance(level, dict):
                    continue
                level_id = level.get("id")
                if not isinstance(level_id, int) or not (10 <= level_id <= 25):
                    continue
                map_name = level.get("map")
                if not isinstance(map_name, str) or not map_name:
                    continue
                map_path = MAPS_DIR / map_name
                if not map_path.exists():
                    continue
                map_data = load_json(map_path)
                spawn_points = map_data.get("spawnPoints", [])
                if not isinstance(spawn_points, list) or not spawn_points:
                    continue
                paths_by_id: dict[str, dict[str, Any]] = {}
                for path in map_data.get("paths", []):
                    if isinstance(path, dict) and isinstance(path.get("id"), str):
                        paths_by_id[path["id"]] = path
                lengths: list[float | None] = []
                for spawn_point in spawn_points:
                    if not isinstance(spawn_point, dict):
                        lengths.append(None)
                        continue
                    target_id = spawn_point.get("targetPathId")
                    path = paths_by_id.get(target_id) if isinstance(target_id, str) else None
                    lengths.append(
                        board_route_length_px(spawn_point, path)
                        if path is not None
                        else None
                    )
                preview = make_spawn_layout("preview", lengths)
                key = (
                    preview.point_count,
                    preview.shortest_index,
                    preview.longest_index,
                )
                if key not in layouts:
                    layouts[key] = spawn_layout(
                        layout_id=(
                            f"{preview.point_count}pt-s{preview.shortest_index + 1}"
                            f"-l{preview.longest_index + 1}"
                        ),
                        point_count=preview.point_count,
                        path_lengths_px=preview.path_lengths_px,
                        shortest_index=preview.shortest_index,
                        longest_index=preview.longest_index,
                    )
    except Exception:
        layouts = {}
    if not layouts:
        for count in (2, 3):
            lengths = [1000.0 + i * 250.0 for i in range(count)]
            layout = make_spawn_layout(
                f"{count}pt-s1-l{count}", lengths
            )
            layouts[(count, layout.shortest_index, layout.longest_index)] = layout
    return sorted(
        layouts.values(),
        key=lambda item: (item.point_count, item.shortest_index, item.longest_index),
    )


def resolve_spawn_selector_index(
    selector: tuple[str, int],
    layout: spawn_layout,
) -> int:
    """Resolves a parsed group selector against one modeled spawn layout."""
    kind, value = selector
    if kind == "numeric":
        return min(value, layout.point_count) - 1
    if kind == "first":
        return 0
    if kind == "last":
        return layout.point_count - 1
    if kind == "shortest":
        return layout.shortest_index
    if kind == "longest":
        return layout.longest_index
    raise ValueError(f"unknown spawn selector kind: {kind}")


def each_required_mobs_for_wave(wave_number: int) -> frozenset[str]:
    """Returns mobs whose groups must fan out or be explicitly pinned."""
    return frozenset(
        mob_id
        for mob_id, first_wave in EACH_REQUIRED_FROM_WAVE.items()
        if wave_number >= first_wave
    )


def validate_frozen_and_structure(
    rounds: list[list[dict[str, Any]]],
    valid_mobs: set[str],
    errors: list[str],
) -> None:
    """Checks shape, mob ids, grouping rules, frozen hashes, and floors."""
    if len(rounds) < WAVE_COUNT:
        errors.append(
            f"expected at least {WAVE_COUNT} waves, found {len(rounds)}"
        )
        return

    for wave_index, wave in enumerate(rounds, start=1):
        if not isinstance(wave, list) or not wave:
            errors.append(f"wave {wave_index}: must be a non-empty array")
            continue
        for group_index, group in enumerate(wave):
            if not group_has_valid_shape(group):
                errors.append(
                    f"wave {wave_index}[{group_index}]: invalid group shape"
                )
                continue
            if "mobs" not in group:
                if wave_index != WAVE_COUNT:
                    errors.append(
                        f"wave {wave_index}[{group_index}]: standalone "
                        "escalation entry only allowed on wave 13"
                    )
                continue
            mobs = group["mobs"]
            for mob_id in mobs:
                if mob_id not in valid_mobs:
                    errors.append(
                        f"wave {wave_index}[{group_index}]: unknown mob "
                        f"'{mob_id}'"
                    )
            if len(mobs) > 1:
                if wave_index <= 4:
                    errors.append(
                        f"wave {wave_index}[{group_index}]: multi-mob group "
                        "not allowed before wave 5"
                    )
                else:
                    low_level = low_level_mobs_for_wave(wave_index)
                    if not set(mobs).issubset(low_level):
                        errors.append(
                            f"wave {wave_index}[{group_index}]: mixed group "
                            f"{mobs} must use only the wave's low-level pool "
                            f"({', '.join(sorted(low_level))})"
                        )
            if not group_interval_floor_ok(group):
                interval = group["interval_ms"]
                errors.append(
                    f"wave {wave_index}[{group_index}] {mobs}: interval "
                    f"{interval['min']}-{interval['max']}ms below floor "
                    f"({', '.join(f'{m}={INTERVAL_FLOORS_MS[m]}' for m in mobs)})"
                )

    for wave_number, expected_hash in EXPECTED_FROZEN_HASHES.items():
        actual_hash = canonical_hash(rounds[wave_number - 1])
        if actual_hash != expected_hash:
            errors.append(
                f"wave {wave_number} changed (frozen snapshot mismatch: "
                f"{actual_hash})"
            )

    if rounds[WAVE_COUNT - 1]:
        last = rounds[WAVE_COUNT - 1][-1]
        if not isinstance(last, dict) or "escalation" not in last:
            errors.append("wave 13: missing standalone escalation entry")
        else:
            escalation = last["escalation"]
            if not isinstance(escalation, dict) or "waves_per_round" not in escalation:
                errors.append("wave 13: escalation block missing fields")


def validate_wave_introductions(
    rounds: list[list[dict[str, Any]]],
    errors: list[str],
) -> None:
    """Checks expected first appearance waves, continuity, and intro spacing."""
    present_by_wave: dict[int, set[str]] = {}
    for wave_number, wave in enumerate(rounds, start=1):
        found: set[str] = set()
        if isinstance(wave, list):
            for group in wave:
                if not isinstance(group, dict):
                    continue
                mobs = group.get("mobs")
                if isinstance(mobs, list):
                    for mob_id in mobs:
                        if isinstance(mob_id, str):
                            found.add(mob_id)
        present_by_wave[wave_number] = found

    for mob_id, expected_wave in EXPECTED_FIRST_WAVE.items():
        first_wave: int | None = None
        for wave_number in range(1, min(WAVE_COUNT, len(rounds)) + 1):
            if mob_id in present_by_wave.get(wave_number, set()):
                first_wave = wave_number
                break
        if first_wave != expected_wave:
            errors.append(
                f"introduction {mob_id}: expected first appearance on wave "
                f"{expected_wave}, found {first_wave}"
            )
        for wave_number in range(expected_wave, min(WAVE_COUNT, len(rounds)) + 1):
            if mob_id not in present_by_wave.get(wave_number, set()):
                errors.append(
                    f"introduction {mob_id}: missing from wave {wave_number} "
                    f"(introduced wave {expected_wave})"
                )



def validate_spawn_point_modes(
    rounds: list[list[dict[str, Any]]],
    errors: list[str],
) -> None:
    """Checks W5+ low-level groups fan out or are explicitly pinned."""
    for wave_number in range(5, min(WAVE_COUNT, len(rounds)) + 1):
        wave = rounds[wave_number - 1]
        if not isinstance(wave, list):
            continue
        required = each_required_mobs_for_wave(wave_number)
        for group_index, group in enumerate(wave):
            if not isinstance(group, dict):
                continue
            mobs = group.get("mobs")
            if not isinstance(mobs, list):
                continue
            if not set(mobs) & required:
                continue
            if group_mode(group) == "each":
                continue
            if group_spawn_selector(group) is not None:
                continue
            errors.append(
                f"wave {wave_number}[{group_index}] {mobs}: low-level "
                "group must use spawn_point_mode 'each' or declare spawn_point"
            )


def expanded_group_count(
    group: dict[str, Any],
    spawn_point_count: int,
) -> tuple[int, int]:
    """Returns a group's min/max spawn count expanded across spawn points."""
    multiplier = spawn_point_count if group_mode(group) == "each" else 1
    return (
        group["count"]["min"] * multiplier,
        group["count"]["max"] * multiplier,
    )


def wave_mob_totals(
    wave: list[dict[str, Any]],
    spawn_point_count: int,
) -> dict[str, tuple[int, int]]:
    """Returns per-mob expanded min/max counts for one wave."""
    totals: dict[str, tuple[int, int]] = {}
    for group in wave:
        if not isinstance(group, dict) or "mobs" not in group:
            continue
        low, high = expanded_group_count(group, spawn_point_count)
        for mob_id in group["mobs"]:
            if not isinstance(mob_id, str):
                continue
            prev_low, prev_high = totals.get(mob_id, (0, 0))
            totals[mob_id] = (prev_low + low, prev_high + high)
    return totals


def first_mob_spawn_bounds_ms(
    wave: list[dict[str, Any]],
    mob_id: str,
) -> tuple[int, int] | None:
    """Returns earliest possible and latest possible first-spawn bounds in ms."""
    groups = [
        group
        for group in wave
        if isinstance(group, dict)
        and "mobs" in group
        and mob_id in group["mobs"]
    ]
    if not groups:
        return None
    earliest_possible = min(
        group["initial_delay_ms"]["min"] for group in groups
    )
    latest_first = min(group["initial_delay_ms"]["max"] for group in groups)
    return earliest_possible, latest_first


def mob_reward_total(mobs: dict[str, Any], mob_id: str) -> float:
    """Returns a mob's reward including recursive spawn_on_death rewards."""
    memo: dict[str, float] = {}

    def total(current_id: str, path: frozenset[str]) -> float:
        if current_id in path:
            return 0.0
        if current_id in memo:
            return memo[current_id]
        entry = mobs.get(current_id, {})
        amount = float(entry.get("reward_gold", 0))
        next_path = path | {current_id}
        for spawned_id in entry.get("spawn_on_death") or []:
            if isinstance(spawned_id, str):
                amount += total(spawned_id, next_path)
        memo[current_id] = amount
        return amount

    return total(mob_id, frozenset())


def run_arrival_model_for_group(
    group: dict[str, Any],
    group_index: int,
) -> run_arrival_model:
    """Builds the modeled last-arrival distribution for one template group."""
    mobs = tuple(str(mob_id) for mob_id in group["mobs"])
    mode = group_mode(group)
    start_max_s = group["initial_delay_ms"]["max"] / 1000.0
    count_max = int(group["count"]["max"])
    interval_min_s = group["interval_ms"]["min"] / 1000.0
    interval_max_s = group["interval_ms"]["max"] / 1000.0
    interval_count = max(0, count_max - 1)
    mean_gap_s = (interval_min_s + interval_max_s) / 2.0
    gap_variance_s2 = (interval_max_s - interval_min_s) ** 2 / 12.0
    mean_last_s = start_max_s + interval_count * mean_gap_s
    sigma_s = math.sqrt(interval_count * gap_variance_s2)
    two_sigma_last_s = mean_last_s + 2.0 * sigma_s
    max_last_s = start_max_s + interval_count * interval_max_s
    return run_arrival_model(
        group_index=group_index,
        mobs=mobs,
        mode=mode,
        start_max_s=start_max_s,
        count_max=count_max,
        interval_min_s=interval_min_s,
        interval_max_s=interval_max_s,
        interval_count=interval_count,
        mean_gap_s=mean_gap_s,
        gap_variance_s2=gap_variance_s2,
        mean_last_s=mean_last_s,
        sigma_s=sigma_s,
        two_sigma_last_s=two_sigma_last_s,
        max_last_s=max_last_s,
    )


def wave_arrival_model_for_wave(
    wave: list[dict[str, Any]],
    wave_number: int,
) -> wave_arrival_model:
    """Builds modeled run arrivals, governing run, and trailing tail."""
    runs = tuple(
        run_arrival_model_for_group(group, group_index)
        for group_index, group in enumerate(wave)
        if "mobs" in group
    )
    governing: run_arrival_model | None = None
    for run in runs:
        if (
            governing is None
            or run.two_sigma_last_s > governing.two_sigma_last_s
        ):
            governing = run
    low_level = low_level_mobs_for_wave(wave_number)
    latest_low_tier: run_arrival_model | None = None
    for run in runs:
        if not run.mobs or not all(mob in low_level for mob in run.mobs):
            continue
        if (
            latest_low_tier is None
            or run.two_sigma_last_s > latest_low_tier.two_sigma_last_s
        ):
            latest_low_tier = run
    trailing_tail_s: float | None = None
    if governing is not None and latest_low_tier is not None:
        trailing_tail_s = (
            governing.two_sigma_last_s - latest_low_tier.two_sigma_last_s
        )
    return wave_arrival_model(
        runs=runs,
        governing=governing,
        latest_low_tier=latest_low_tier,
        trailing_tail_s=trailing_tail_s,
        modeled_duration_s=(
            governing.two_sigma_last_s if governing is not None else 0.0
        ),
    )


def wave_modeled_duration_ms(
    wave: list[dict[str, Any]],
    wave_number: int,
) -> float:
    """Returns the governing run's two-sigma last arrival in milliseconds."""
    return wave_arrival_model_for_wave(wave, wave_number).modeled_duration_s * 1000.0


def wave_duration_ms(wave: list[dict[str, Any]]) -> float:
    """Returns the maximum possible last-spawn time in milliseconds (hard max)."""
    latest: float = 0.0
    for group in wave:
        if "mobs" not in group:
            continue
        latest = max(
            latest,
            group["initial_delay_ms"]["max"]
            + (group["count"]["max"] - 1) * group["interval_ms"]["max"],
        )
    return latest


def wave_bounty_mid(
    wave: list[dict[str, Any]],
    mobs: dict[str, Any],
    spawn_point_count: int,
) -> float:
    """Returns mid-range bounty expanded for the spawn-point count."""
    total = 0.0
    for group in wave:
        if "mobs" not in group:
            continue
        multiplier = spawn_point_count if group_mode(group) == "each" else 1
        mean_count = (
            (group["count"]["min"] + group["count"]["max"]) / 2.0
            * multiplier
        )
        mean_reward = sum(
            mob_reward_total(mobs, mob_id) for mob_id in group["mobs"]
        ) / len(group["mobs"])
        total += mean_count * mean_reward
    return total


def wave_bounty_range(
    wave: list[dict[str, Any]],
    mobs: dict[str, Any],
    spawn_point_count: int,
) -> tuple[float, float]:
    """Returns the min/max possible bounty range for a wave."""
    low = 0.0
    high = 0.0
    for group in wave:
        if "mobs" not in group:
            continue
        multiplier = spawn_point_count if group_mode(group) == "each" else 1
        rewards = [mob_reward_total(mobs, mob_id) for mob_id in group["mobs"]]
        low += group["count"]["min"] * min(rewards) * multiplier
        high += group["count"]["max"] * max(rewards) * multiplier
    return low, high


def validate_bounty_caps(
    rounds: list[list[dict[str, Any]]],
    mobs: dict[str, Any],
    spawn_point_counts: list[int],
    errors: list[str],
) -> None:
    """Checks that waves 4+ reach the per-wave bounty cap in every roll."""
    for wave_number in range(4, WAVE_COUNT + 1):
        wave = rounds[wave_number - 1]
        for spawn_point_count in spawn_point_counts:
            bounty_low, _bounty_high = wave_bounty_range(
                wave, mobs, spawn_point_count
            )
            if bounty_low + 1e-9 < BOUNTY_CAP:
                errors.append(
                    f"bounty cap ({spawn_point_count}pt): wave {wave_number} "
                    f"minimum bounty {bounty_low:.0f} below cap "
                    f"{BOUNTY_CAP:.0f}"
                )


def validate_low_level_variety(
    rounds: list[list[dict[str, Any]]],
    mobs: dict[str, Any],
    errors: list[str],
) -> None:
    """Checks mixed low-level runs and toughness-scaled appearance variety."""
    for wave_number in range(5, WAVE_COUNT + 1):
        wave = rounds[wave_number - 1]
        low_level = low_level_mobs_for_wave(wave_number)
        groups = [
            group
            for group in wave
            if isinstance(group, dict) and "mobs" in group
        ]
        mixed_participation: dict[str, int] = {
            mob_id: 0 for mob_id in low_level
        }
        unique_signatures: dict[str, set[str]] = {
            mob_id: set() for mob_id in low_level
        }
        for group in groups:
            mobs_in_group = group["mobs"]
            is_mixed = len(mobs_in_group) > 1
            for mob_id in mobs_in_group:
                if mob_id in unique_signatures:
                    unique_signatures[mob_id].add(canonical_hash(group))
                    if is_mixed:
                        mixed_participation[mob_id] += 1
        scores: dict[str, int] = {
            mob_id: len(signatures)
            for mob_id, signatures in unique_signatures.items()
        }
        for mob_id in sorted(low_level):
            if scores[mob_id] == 0:
                errors.append(
                    f"low-level variety: wave {wave_number} missing "
                    f"low-level mob '{mob_id}'"
                )
                continue
            if scores[mob_id] < MIN_LOW_LEVEL_DISTINCT_GROUPS:
                errors.append(
                    f"low-level variety: wave {wave_number} mob '{mob_id}' "
                    f"appears in only {scores[mob_id]} distinct group(s) "
                    f"(need {MIN_LOW_LEVEL_DISTINCT_GROUPS})"
                )
            if mixed_participation[mob_id] < 1:
                errors.append(
                    f"low-level variety: wave {wave_number} low-level mob "
                    f"'{mob_id}' never appears in a mixed-candidate group"
                )
        ordered = sorted(
            (
                mob_id
                for mob_id in low_level
                if scores[mob_id] > 0
            ),
            key=lambda mob_id: (
                float(mobs.get(mob_id, {}).get("hp", 0)),
                mob_id,
            ),
        )
        for weaker, tougher in zip(ordered, ordered[1:]):
            if scores[tougher] < scores[weaker]:
                errors.append(
                    f"low-level variety: wave {wave_number} tougher "
                    f"'{tougher}' appears in {scores[tougher]} distinct "
                    f"groups, fewer than weaker '{weaker}' "
                    f"({scores[weaker]})"
                )
        mixed_groups = sum(1 for group in groups if len(group["mobs"]) > 1)
        if mixed_groups < MIN_LOW_LEVEL_MIXED_GROUPS:
            errors.append(
                f"low-level variety: wave {wave_number} has only "
                f"{mixed_groups} mixed-candidate group(s) "
                f"(need {MIN_LOW_LEVEL_MIXED_GROUPS})"
            )


def validate_retune_timing(
    rounds: list[list[dict[str, Any]]],
    errors: list[str],
) -> None:
    """Checks W5+ durations and requested first-spawn windows."""
    duration_low, duration_high = WAVE_DURATION_BAND_S
    matted_low, matted_high = W6_MATTED_START_BAND_S
    heavy_low, heavy_high = HEAVY_START_WINDOW_S
    for wave_number in range(
        DURATION_BAND_FROM_WAVE, min(WAVE_COUNT, len(rounds)) + 1
    ):
        wave = rounds[wave_number - 1]
        if not isinstance(wave, list):
            continue
        duration_s = wave_modeled_duration_ms(wave, wave_number) / 1000.0
        if duration_s < duration_low or duration_s > duration_high:
            errors.append(
                f"retune timing: wave {wave_number} modeled duration "
                f"{duration_s:.1f}s outside {duration_low:.0f}-"
                f"{duration_high:.0f}s"
            )
        if wave_number == 6:
            matted_bounds = first_mob_spawn_bounds_ms(wave, "matted_wolf")
            if matted_bounds is None:
                errors.append(
                    "retune timing: wave 6 missing matted_wolf start"
                )
            elif (
                matted_bounds[0] < int(matted_low * 1000)
                or matted_bounds[1] > int(matted_high * 1000)
            ):
                errors.append(
                    "retune timing: wave 6 first matted_wolf spawn bounds "
                    f"{matted_bounds[0]}-{matted_bounds[1]}ms outside "
                    f"{matted_low:.0f}-{matted_high:.0f}s"
                )
            tri_bounds = first_mob_spawn_bounds_ms(wave, "triboar")
            if tri_bounds is None:
                errors.append(
                    "retune timing: wave 6 missing triboar start"
                )
            elif (
                tri_bounds[0] < int(heavy_low * 1000)
                or tri_bounds[1] > int(heavy_high * 1000)
            ):
                errors.append(
                    "retune timing: wave 6 first triboar spawn bounds "
                    f"{tri_bounds[0]}-{tri_bounds[1]}ms outside "
                    f"{heavy_low:.0f}-{heavy_high:.0f}s"
                )
        if wave_number >= 7:
            dire_low, dire_high = DIRE_WOLF_START_OVERRIDES_S.get(
                wave_number, (heavy_low, heavy_high)
            )
            dire_bounds = first_mob_spawn_bounds_ms(wave, "dire_wolf")
            if dire_bounds is None:
                errors.append(
                    f"retune timing: wave {wave_number} missing dire_wolf start"
                )
            elif (
                dire_bounds[0] < int(dire_low * 1000)
                or dire_bounds[1] > int(dire_high * 1000)
            ):
                errors.append(
                    f"retune timing: wave {wave_number} first dire_wolf "
                    f"spawn bounds {dire_bounds[0]}-{dire_bounds[1]}ms "
                    f"outside {dire_low:.0f}-{dire_high:.0f}s"
                )


def validate_modeled_trailing_tails(
    rounds: list[list[dict[str, Any]]],
    errors: list[str],
) -> None:
    """Checks modeled two-sigma trailing single-type/low-tier tails."""
    limit_s = min(MAX_TRAILING_SINGLE_TYPE_S, MAX_TRAILING_LOW_TIER_ONLY_S)
    for wave_number in range(4, min(WAVE_COUNT, len(rounds)) + 1):
        wave = rounds[wave_number - 1]
        if not isinstance(wave, list):
            continue
        model = wave_arrival_model_for_wave(wave, wave_number)
        if (
            model.governing is None
            or model.latest_low_tier is None
            or model.trailing_tail_s is None
        ):
            continue
        if model.trailing_tail_s > limit_s:
            governing = model.governing
            low_tier = model.latest_low_tier
            errors.append(
                f"modeled tail: wave {wave_number} trailing two-sigma tail "
                f"{model.trailing_tail_s:.2f}s (> {limit_s:.1f}s): "
                f"group {governing.group_index} {list(governing.mobs)} "
                f"arrives at {governing.two_sigma_last_s:.2f}s, latest "
                f"low-tier group {low_tier.group_index} "
                f"{list(low_tier.mobs)} at {low_tier.two_sigma_last_s:.2f}s"
            )


def wave_spawn_rate_mid(
    wave: list[dict[str, Any]],
    spawn_point_count: int,
    wave_number: int,
) -> float:
    """Returns expanded midpoint spawns per second for a wave."""
    count_mid = 0.0
    for group in wave:
        if not isinstance(group, dict) or "mobs" not in group:
            continue
        multiplier = spawn_point_count if group_mode(group) == "each" else 1
        count_mid += (
            (group["count"]["min"] + group["count"]["max"]) / 2.0
            * multiplier
        )
    duration_s = wave_modeled_duration_ms(wave, wave_number) / 1000.0
    return count_mid / duration_s if duration_s > 1e-9 else 0.0


def validate_cadence_ladder(
    rounds: list[list[dict[str, Any]]],
    errors: list[str],
) -> None:
    """Checks the W5-W13 great-wolf/boar interval caps and W5 anchors."""
    w5_great_low, w5_great_high = W5_GREAT_WOLF_INTERVAL_BAND_MS
    w5_boar_low, w5_boar_high = W5_BOAR_INTERVAL_BAND_MS
    previous_great_cap: int | None = None
    previous_boar_cap: int | None = None
    for wave_number in range(
        CADENCE_FROM_WAVE, min(WAVE_COUNT, len(rounds)) + 1
    ):
        wave = rounds[wave_number - 1]
        if not isinstance(wave, list):
            continue
        great_cap = GREAT_WOLF_MAX_INTERVAL_MS_BY_WAVE.get(wave_number)
        boar_cap = BOAR_MAX_INTERVAL_MS_BY_WAVE.get(wave_number)
        if great_cap is None or boar_cap is None:
            continue
        if previous_great_cap is not None and great_cap > previous_great_cap:
            errors.append(
                f"cadence ladder: wave {wave_number} great_wolf cap "
                f"{great_cap}ms loosens from wave {wave_number - 1} "
                f"({previous_great_cap}ms)"
            )
        if previous_boar_cap is not None and boar_cap > previous_boar_cap:
            errors.append(
                f"cadence ladder: wave {wave_number} boar cap "
                f"{boar_cap}ms loosens from wave {wave_number - 1} "
                f"({previous_boar_cap}ms)"
            )
        previous_great_cap = great_cap
        previous_boar_cap = boar_cap
        for group_index, group in enumerate(wave):
            if not isinstance(group, dict) or "mobs" not in group:
                continue
            mobs = group["mobs"]
            interval = group["interval_ms"]
            if wave_number == 5:
                if "great_wolf" in mobs and (
                    interval["min"] < w5_great_low
                    or interval["max"] > w5_great_high
                ):
                    errors.append(
                        f"cadence ladder: wave 5 group {group_index} "
                        f"{mobs} great_wolf interval "
                        f"{interval['min']}-{interval['max']}ms outside "
                        f"{w5_great_low}-{w5_great_high}ms"
                    )
                if "boar" in mobs and (
                    interval["min"] < w5_boar_low
                    or interval["max"] > w5_boar_high
                ):
                    errors.append(
                        f"cadence ladder: wave 5 group {group_index} "
                        f"{mobs} boar interval "
                        f"{interval['min']}-{interval['max']}ms outside "
                        f"{w5_boar_low}-{w5_boar_high}ms"
                    )
            else:
                # Mixed low-level groups must also respect mob floors, which
                # can exceed a tight pure-stream cap in late waves; the
                # ladder caps the main single-mob support streams.
                if mobs == ["great_wolf"] and interval["max"] > great_cap:
                    errors.append(
                        f"cadence ladder: wave {wave_number} group "
                        f"{group_index} great_wolf interval max "
                        f"{interval['max']}ms above cap {great_cap}ms"
                    )
                if mobs == ["boar"] and interval["max"] > boar_cap:
                    errors.append(
                        f"cadence ladder: wave {wave_number} group "
                        f"{group_index} boar interval max "
                        f"{interval['max']}ms above cap {boar_cap}ms"
                    )


def validate_spawn_density_escalation(
    rounds: list[list[dict[str, Any]]],
    spawn_layouts: list[spawn_layout],
    errors: list[str],
) -> None:
    """Checks that W5-W13 expanded midpoint spawn rate strictly rises."""
    for layout in spawn_layouts:
        previous_rate: float | None = None
        previous_wave: int | None = None
        for wave_number in range(
            CADENCE_FROM_WAVE, min(WAVE_COUNT, len(rounds)) + 1
        ):
            wave = rounds[wave_number - 1]
            if not isinstance(wave, list):
                continue
            rate = wave_spawn_rate_mid(wave, layout.point_count, wave_number)
            if previous_rate is not None and rate <= previous_rate + 1e-9:
                errors.append(
                    f"density escalation (layout={layout.layout_id}): wave "
                    f"{wave_number} spawn rate {rate:.2f}/s must exceed "
                    f"wave {previous_wave} {previous_rate:.2f}/s"
                )
            previous_rate = rate
            previous_wave = wave_number


def validate_retune_roster(
    rounds: list[list[dict[str, Any]]],
    spawn_layouts: list[spawn_layout],
    errors: list[str],
) -> None:
    """Checks W6+ tri-boar/dire-wolf volume, modes, and per-wave escalation."""
    tri_low, tri_high = W6_TRIBOAR_COUNT_BAND
    for layout in spawn_layouts:
        point_count = layout.point_count
        previous_tri_low: int | None = None
        previous_dire_low: int | None = None
        for wave_number in range(RETUNE_FROM_WAVE, min(WAVE_COUNT, len(rounds)) + 1):
            wave = rounds[wave_number - 1]
            if not isinstance(wave, list):
                continue
            totals = wave_mob_totals(wave, point_count)
            tri_low_total, tri_high_total = totals.get("triboar", (0, 0))
            dire_low_total, _dire_high_total = totals.get("dire_wolf", (0, 0))
            tri_groups = [
                group
                for group in wave
                if isinstance(group, dict)
                and "mobs" in group
                and "triboar" in group["mobs"]
            ]
            tri_each = any(group_mode(group) == "each" for group in tri_groups)
            if wave_number == 6:
                if (
                    tri_low_total < tri_low
                    or tri_high_total > tri_high
                ):
                    errors.append(
                        f"retune roster (layout={layout.layout_id}): wave 6 "
                        f"triboar total {tri_low_total}-{tri_high_total} "
                        f"outside {tri_low}-{tri_high}"
                    )
                if tri_each:
                    errors.append(
                        f"retune roster (layout={layout.layout_id}): wave 6 "
                        "triboar must not use spawn_point_mode 'each'"
                    )
            elif wave_number == 7:
                if tri_low_total < 30:
                    errors.append(
                        f"retune roster (layout={layout.layout_id}): wave 7 "
                        f"triboar total {tri_low_total} below 30"
                    )
                if tri_each:
                    errors.append(
                        f"retune roster (layout={layout.layout_id}): wave 7 "
                        "triboar must not use spawn_point_mode 'each'"
                    )
            else:
                if not tri_each:
                    errors.append(
                        f"retune roster (layout={layout.layout_id}): wave "
                        f"{wave_number} needs a triboar group with "
                        "spawn_point_mode 'each'"
                    )
                if previous_tri_low is not None and tri_low_total <= previous_tri_low:
                    errors.append(
                        f"retune roster (layout={layout.layout_id}): wave "
                        f"{wave_number} triboar total {tri_low_total} must "
                        f"exceed wave {wave_number - 1} minimum "
                        f"{previous_tri_low}"
                    )
            previous_tri_low = tri_low_total
            if wave_number >= 8:
                required_dire = DIRE_WOLF_MIN_TOTAL_BY_WAVE.get(wave_number, 0)
                if dire_low_total < required_dire:
                    errors.append(
                        f"retune roster (layout={layout.layout_id}): wave "
                        f"{wave_number} dire_wolf total {dire_low_total} "
                        f"below {required_dire}"
                    )
                if previous_dire_low is not None and dire_low_total <= previous_dire_low:
                    errors.append(
                        f"retune roster (layout={layout.layout_id}): wave "
                        f"{wave_number} dire_wolf total {dire_low_total} must "
                        f"exceed wave {wave_number - 1} minimum "
                        f"{previous_dire_low}"
                    )
            previous_dire_low = dire_low_total


def validate_composition_variety(
    rounds: list[list[dict[str, Any]]],
    errors: list[str],
) -> None:
    """Rejects duplicate mixed low-level template groups within W6+ waves."""
    for wave_number in range(RETUNE_FROM_WAVE, min(WAVE_COUNT, len(rounds)) + 1):
        wave = rounds[wave_number - 1]
        if not isinstance(wave, list):
            continue
        seen: set[tuple[Any, ...]] = set()
        for group_index, group in enumerate(wave):
            if not isinstance(group, dict) or "mobs" not in group:
                continue
            mobs = group.get("mobs")
            if not isinstance(mobs, list) or len(mobs) <= 1:
                continue
            signature = (
                tuple(sorted(mobs)),
                group["count"]["min"],
                group["count"]["max"],
                group["interval_ms"]["min"],
                group["interval_ms"]["max"],
                group_mode(group),
                group_spawn_selector(group),
            )
            if signature in seen:
                errors.append(
                    f"composition variety: wave {wave_number} group "
                    f"{group_index} repeats mixed group {mobs}"
                )
            seen.add(signature)


def merge_intervals(
    intervals: list[tuple[float, float]],
) -> list[tuple[float, float]]:
    """Merges overlapping/adjacent [start, end] intervals."""
    if not intervals:
        return []
    ordered = sorted(intervals)
    merged: list[list[float]] = [[ordered[0][0], ordered[0][1]]]
    for start, end in ordered[1:]:
        if start <= merged[-1][1] + 1e-9:
            merged[-1][1] = max(merged[-1][1], end)
        else:
            merged.append([start, end])
    return [(start, end) for start, end in merged]


def subtract_intervals(
    base: list[tuple[float, float]],
    remove: list[tuple[float, float]],
) -> list[tuple[float, float]]:
    """Returns base intervals minus remove intervals."""
    result: list[tuple[float, float]] = []
    j = 0
    for start, end in base:
        cursor = start
        while j < len(remove) and remove[j][1] <= cursor:
            j += 1
        k = j
        while k < len(remove) and remove[k][0] < end:
            if remove[k][0] > cursor:
                result.append((cursor, min(remove[k][0], end)))
            cursor = max(cursor, remove[k][1])
            if cursor >= end:
                break
            k += 1
        if cursor < end:
            result.append((cursor, end))
    return [piece for piece in result if piece[1] > piece[0] + 1e-9]


def interval_list_has(
    intervals: list[tuple[float, float]],
    starts: list[float],
    time: float,
) -> bool:
    """Returns whether time is inside any [start, end] interval."""
    index = bisect.bisect_right(starts, time + 1e-9) - 1
    return index >= 0 and time <= intervals[index][1] + 1e-9


def build_interval_index(
    intervals: list[tuple[float, float]],
) -> tuple[list[tuple[float, float]], list[float]]:
    """Merges intervals and builds the parallel start array for lookups."""
    merged = merge_intervals(intervals)
    return merged, [start for start, _ in merged]


def heavy_support_requirement_groups(mob_id: str) -> tuple[tuple[str, ...], ...]:
    """Returns support requirement groups; each group needs one alive mob."""
    groups: dict[str, tuple[tuple[str, ...], ...]] = {
        "boar": (("dire_rat",), ("wolf", "great_wolf")),
        "matted_wolf": (("dire_rat",), ("boar", "great_wolf")),
        "triboar": (
            ("dire_rat",),
            ("matted_wolf", "boar"),
            ("great_wolf", "wolf"),
        ),
        "dire_wolf": (
            ("dire_rat",),
            ("triboar", "matted_wolf", "boar"),
            ("great_wolf",),
            ("wolf",),
        ),
    }
    return groups.get(mob_id, ())


def heavy_support_ok(mob_id: str, alive: set[str]) -> bool:
    """Returns whether the board composition satisfies a heavy unit's support."""
    return all(
        any(candidate in alive for candidate in group)
        for group in heavy_support_requirement_groups(mob_id)
    )


def missing_heavy_support(mob_id: str, alive: set[str]) -> tuple[str, ...]:
    """Returns plain-language support requirements currently missing."""
    missing: list[str] = []
    for group in heavy_support_requirement_groups(mob_id):
        if not any(candidate in alive for candidate in group):
            missing.append(" or ".join(group))
    return tuple(missing)


def effective_lifetimes(mobs: dict[str, Any]) -> dict[str, float]:
    """Returns effective alive time per mob (time to the kill zone)."""
    return {
        mob_id: (
            REFERENCE_PATH_PX
            * KILL_ZONE_PATH_FRACTION
            / (float(entry.get("speed", 1.0)) * 60.0)
        )
        for mob_id, entry in mobs.items()
    }


def merged_type_intervals(
    timed_entries: list[dict[str, Any]],
    mob_lifetimes: dict[str, float],
    allowed_mobs: frozenset[str] | None = None,
) -> dict[str, list[tuple[float, float]]]:
    """Returns merged effectively-alive intervals for each mob type."""
    by_type: dict[str, list[tuple[float, float]]] = {}
    for entry in timed_entries:
        enemy_id = entry["enemy_id"]
        if allowed_mobs is not None and enemy_id not in allowed_mobs:
            continue
        alive_end = entry["last_s"] + mob_lifetimes.get(enemy_id, 0.0)
        if alive_end <= entry["start_s"] + 1e-9:
            continue
        by_type.setdefault(enemy_id, []).append(
            (entry["start_s"], alive_end)
        )
    return {
        enemy_id: merge_intervals(intervals)
        for enemy_id, intervals in by_type.items()
    }


def concurrent_type_seconds(
    timed_entries: list[dict[str, Any]],
    mob_lifetimes: dict[str, float],
    min_types: int,
    allowed_mobs: frozenset[str] | None = None,
) -> float:
    """Returns total seconds with at least min_types distinct mobs alive."""
    by_type = merged_type_intervals(
        timed_entries, mob_lifetimes, allowed_mobs
    )
    events: list[tuple[float, int]] = []
    for intervals in by_type.values():
        for start, end in intervals:
            events.append((start, 1))
            events.append((end, -1))
    if not events:
        return 0.0
    events.sort(key=lambda item: (item[0], item[1]))
    active = 0
    total = 0.0
    previous = events[0][0]
    index = 0
    while index < len(events):
        time = events[index][0]
        if time > previous and active >= min_types:
            total += time - previous
        while index < len(events) and abs(events[index][0] - time) < 1e-9:
            active += events[index][1]
            index += 1
        previous = time
    return total


def trailing_single_type_seconds(
    timed_entries: list[dict[str, Any]],
    mob_lifetimes: dict[str, float],
) -> float:
    """Returns the trailing seconds where fewer than two mob types are alive."""
    by_type = merged_type_intervals(timed_entries, mob_lifetimes)
    if not by_type:
        return 0.0
    events: list[tuple[float, int]] = []
    total_end = 0.0
    for intervals in by_type.values():
        for start, end in intervals:
            events.append((start, 1))
            events.append((end, -1))
            total_end = max(total_end, end)
    events.sort(key=lambda item: (item[0], item[1]))
    active = 0
    last_multi_end = 0.0
    previous = events[0][0]
    index = 0
    while index < len(events):
        time = events[index][0]
        if time > previous and active >= 2:
            last_multi_end = max(last_multi_end, time)
        while index < len(events) and abs(events[index][0] - time) < 1e-9:
            active += events[index][1]
            index += 1
        if active >= 2:
            last_multi_end = max(last_multi_end, time)
        previous = time
    return max(0.0, total_end - last_multi_end)


def trailing_low_tier_only_seconds(
    timed_entries: list[dict[str, Any]],
    mob_lifetimes: dict[str, float],
    top_tier_mobs: frozenset[str],
) -> float:
    """Returns trailing seconds after the last top-tier mob has expired."""
    by_type = merged_type_intervals(timed_entries, mob_lifetimes)
    if not by_type:
        return 0.0
    total_end = 0.0
    last_top_end = 0.0
    for enemy_id, intervals in by_type.items():
        for _start, end in intervals:
            total_end = max(total_end, end)
            if enemy_id in top_tier_mobs:
                last_top_end = max(last_top_end, end)
    return max(0.0, total_end - last_top_end)


def max_low_diversity_lull_seconds(
    timed_entries: list[dict[str, Any]],
    mob_lifetimes: dict[str, float],
    span_end_s: float,
    min_types: int,
) -> float:
    """Returns the longest interior stretch with fewer than min_types alive."""
    if span_end_s <= 1e-9:
        return 0.0
    by_type = merged_type_intervals(timed_entries, mob_lifetimes)
    events: list[tuple[float, int]] = []
    for intervals in by_type.values():
        for start, end in intervals:
            clipped_start = max(0.0, start)
            clipped_end = min(span_end_s, end)
            if clipped_end > clipped_start + 1e-9:
                events.append((clipped_start, 1))
                events.append((clipped_end, -1))
    if not events:
        return span_end_s
    events.sort(key=lambda item: (item[0], item[1]))
    active = 0
    worst = 0.0
    current = 0.0
    previous = 0.0
    index = 0
    while index < len(events):
        time = events[index][0]
        if time > previous + 1e-9:
            if active < min_types:
                current += time - previous
                worst = max(worst, current)
            else:
                current = 0.0
        while index < len(events) and abs(events[index][0] - time) < 1e-9:
            active += events[index][1]
            index += 1
        previous = max(previous, time)
    if span_end_s > previous + 1e-9 and active < min_types:
        current += span_end_s - previous
        worst = max(worst, current)
    return worst


def longest_low_diversity_lull_window(
    timed_entries: list[dict[str, Any]],
    mob_lifetimes: dict[str, float],
    span_end_s: float,
    min_types: int,
) -> tuple[float, float, float, tuple[str, ...]] | None:
    """Returns (start, end, duration, alive_mobs) for the worst lull window."""
    if span_end_s <= 1e-9:
        return None
    by_type = merged_type_intervals(timed_entries, mob_lifetimes)
    points: set[float] = {0.0, span_end_s}
    for intervals in by_type.values():
        for start, end in intervals:
            clipped_start = max(0.0, start)
            clipped_end = min(span_end_s, end)
            if clipped_end > clipped_start + 1e-9:
                points.add(clipped_start)
                points.add(clipped_end)
    ordered = sorted(points)
    worst: tuple[float, float, float, tuple[str, ...]] | None = None
    current_start: float | None = None
    current_end = 0.0
    current_alive: tuple[str, ...] = ()
    for left, right in zip(ordered, ordered[1:]):
        if right <= left + 1e-9:
            continue
        midpoint = (left + right) / 2.0
        alive = tuple(
            sorted(
                mob_id
                for mob_id, intervals in by_type.items()
                if any(
                    start - 1e-9 <= midpoint <= end + 1e-9
                    for start, end in intervals
                )
            )
        )
        if len(alive) < min_types:
            if current_start is None:
                current_start = left
            current_end = right
            current_alive = alive
            duration = current_end - current_start
            if worst is None or duration > worst[2]:
                worst = (
                    current_start,
                    current_end,
                    duration,
                    current_alive,
                )
        else:
            current_start = None
    return worst


def longest_top_tier_only_window(
    timed_entries: list[dict[str, Any]],
    mob_lifetimes: dict[str, float],
    top_tier_mobs: frozenset[str],
) -> tuple[float, float, float, tuple[str, ...]] | None:
    """Returns (start, end, duration, alive_mobs) for the worst top-tier-only span."""
    by_type = merged_type_intervals(timed_entries, mob_lifetimes)
    if not by_type:
        return None
    points: set[float] = {0.0}
    for intervals in by_type.values():
        for start, end in intervals:
            points.add(start)
            points.add(end)
    ordered = sorted(points)
    worst: tuple[float, float, float, tuple[str, ...]] | None = None
    current_start: float | None = None
    current_end = 0.0
    current_alive: tuple[str, ...] = ()
    for left, right in zip(ordered, ordered[1:]):
        if right <= left + 1e-9:
            continue
        midpoint = (left + right) / 2.0
        alive = tuple(
            sorted(
                mob_id
                for mob_id, intervals in by_type.items()
                if any(
                    start - 1e-9 <= midpoint <= end + 1e-9
                    for start, end in intervals
                )
            )
        )
        is_top_only = bool(alive) and all(
            mob_id in top_tier_mobs for mob_id in alive
        )
        if is_top_only:
            if current_start is None:
                current_start = left
            current_end = right
            current_alive = alive
            duration = current_end - current_start
            if worst is None or duration > worst[2]:
                worst = (
                    current_start,
                    current_end,
                    duration,
                    current_alive,
                )
        else:
            current_start = None
    return worst


def max_low_level_lane_gap(
    timed_entries: list[dict[str, Any]],
    spawn_point_count: int,
    low_level_mobs: frozenset[str],
) -> float:
    """Returns the worst low-level spawn-window gap across spawn points."""
    if spawn_point_count <= 0:
        return 0.0
    worst = 0.0
    for point_index in range(spawn_point_count):
        intervals = [
            (entry["start_s"], entry["last_s"])
            for entry in timed_entries
            if entry["point"] == point_index
            and entry["enemy_id"] in low_level_mobs
        ]
        merged = merge_intervals(intervals)
        if not merged:
            return float("inf")
        for (_prev_start, prev_end), (next_start, _next_end) in zip(
            merged, merged[1:]
        ):
            worst = max(worst, max(0.0, next_start - prev_end))
    return worst


def alive_coverage_stats(
    timed_entries: list[dict[str, Any]],
    mob_lifetimes: dict[str, float],
    mob_id: str,
    span_end_s: float,
) -> tuple[float, float, float | None]:
    """Returns (coverage ratio, max alive gap, first spawn time) in [0, span]."""
    if span_end_s <= 1e-9:
        return 0.0, 0.0, None
    starts = [
        entry["start_s"]
        for entry in timed_entries
        if entry["enemy_id"] == mob_id
    ]
    first_start = min(starts) if starts else None
    intervals: list[tuple[float, float]] = []
    for entry in timed_entries:
        if entry["enemy_id"] != mob_id:
            continue
        clipped_start = max(0.0, entry["start_s"])
        clipped_end = min(
            span_end_s,
            entry["last_s"] + mob_lifetimes.get(mob_id, 0.0),
        )
        if clipped_end > clipped_start + 1e-9:
            intervals.append((clipped_start, clipped_end))
    merged = merge_intervals(intervals)
    covered = sum(end - start for start, end in merged)
    coverage = max(0.0, min(1.0, covered / span_end_s))
    max_gap = 0.0
    cursor = 0.0
    for start, end in merged:
        max_gap = max(max_gap, max(0.0, start - cursor))
        cursor = max(cursor, end)
    max_gap = max(max_gap, max(0.0, span_end_s - cursor))
    return coverage, max_gap, first_start


def heavy_window_bounds(
    timed_entries: list[dict[str, Any]],
) -> tuple[float, float] | None:
    """Returns first heavy spawn and last heavy spawn times for a sample."""
    heavy = [
        entry
        for entry in timed_entries
        if entry["enemy_id"] in SUPPORT_REQUIRED_MOBS
    ]
    if not heavy:
        return None
    return (
        min(entry["start_s"] for entry in heavy),
        max(entry["last_s"] for entry in heavy),
    )


def alive_coverage_between(
    timed_entries: list[dict[str, Any]],
    mob_lifetimes: dict[str, float],
    mob_id: str,
    window_start_s: float,
    window_end_s: float,
) -> tuple[float, float]:
    """Returns coverage fraction and max alive gap within a bounded window."""
    if window_end_s <= window_start_s + 1e-9:
        return 0.0, 0.0
    intervals: list[tuple[float, float]] = []
    for entry in timed_entries:
        if entry["enemy_id"] != mob_id:
            continue
        clipped_start = max(window_start_s, entry["start_s"])
        clipped_end = min(
            window_end_s,
            entry["last_s"] + mob_lifetimes.get(mob_id, 0.0),
        )
        if clipped_end > clipped_start + 1e-9:
            intervals.append((clipped_start, clipped_end))
    merged = merge_intervals(intervals)
    covered = sum(end - start for start, end in merged)
    coverage = max(
        0.0,
        min(1.0, covered / (window_end_s - window_start_s)),
    )
    max_gap = 0.0
    cursor = window_start_s
    for start, end in merged:
        max_gap = max(max_gap, max(0.0, start - cursor))
        cursor = max(cursor, end)
    max_gap = max(max_gap, max(0.0, window_end_s - cursor))
    return coverage, max_gap


def concurrent_types_coverage_seconds(
    timed_entries: list[dict[str, Any]],
    mob_lifetimes: dict[str, float],
    min_types: int,
    allowed_mobs: frozenset[str],
    span_end_s: float,
) -> float:
    """Returns seconds in [0, span] with at least min_types allowed mobs alive."""
    if span_end_s <= 1e-9:
        return 0.0
    by_type = merged_type_intervals(
        timed_entries, mob_lifetimes, allowed_mobs
    )
    events: list[tuple[float, int]] = []
    for intervals in by_type.values():
        for start, end in intervals:
            clipped_start = max(0.0, start)
            clipped_end = min(span_end_s, end)
            if clipped_end > clipped_start + 1e-9:
                events.append((clipped_start, 1))
                events.append((clipped_end, -1))
    if not events:
        return 0.0
    events.sort(key=lambda item: (item[0], item[1]))
    active = 0
    total = 0.0
    previous = 0.0
    index = 0
    while index < len(events):
        time = events[index][0]
        if time > previous and active >= min_types:
            total += min(time, span_end_s) - previous
        while index < len(events) and abs(events[index][0] - time) < 1e-9:
            active += events[index][1]
            index += 1
        previous = time
    if span_end_s > previous and active >= min_types:
        total += span_end_s - previous
    return total


def spawned_count_for_mob(
    timed_entries: list[dict[str, Any]], mob_id: str
) -> int:
    """Returns total spawned count for one mob across all sampled entries."""
    return sum(
        int(entry["count"])
        for entry in timed_entries
        if entry["enemy_id"] == mob_id
    )


def sample_spawn_interval_ms(
    interval_range: dict[str, Any],
    rng: random.Random,
) -> int:
    """Samples one inclusive inter-spawn gap in milliseconds."""
    return rng.randint(
        int(interval_range["min"]), int(interval_range["max"])
    )


def sample_spawn_times_s(
    count: int,
    initial_delay_ms: int,
    interval_range: dict[str, Any],
    rng: random.Random,
) -> list[float]:
    """Samples absolute spawn times in seconds with an independent gap per spawn."""
    current_ms = float(initial_delay_ms)
    times_ms = [current_ms]
    for _ in range(max(0, count - 1)):
        current_ms += sample_spawn_interval_ms(interval_range, rng)
        times_ms.append(current_ms)
    return [value / 1000.0 for value in times_ms]


def expand_group_sample(
    group: dict[str, Any],
    rng: random.Random,
) -> dict[str, Any]:
    """Samples one lane of a template group."""
    count = rng.randint(group["count"]["min"], group["count"]["max"])
    initial_delay_ms = rng.randint(
        group["initial_delay_ms"]["min"],
        group["initial_delay_ms"]["max"],
    )
    return {
        "enemy_id": rng.choice(group["mobs"]),
        "count": count,
        "initial_delay_ms": initial_delay_ms,
        "spawn_times_s": sample_spawn_times_s(
            count, initial_delay_ms, group["interval_ms"], rng
        ),
    }


def simulate_wave(
    wave: list[dict[str, Any]],
    mobs: dict[str, Any],
    layout: spawn_layout,
    samples: int,
    wave_number: int,
) -> wave_sim_result:
    """Samples resolved schedules for a wave and aggregates invariants."""
    spawn_point_count = layout.point_count
    lifetimes = effective_lifetimes(mobs)
    low_level = low_level_mobs_for_wave(wave_number)
    top_tier = top_tier_mobs_for_wave(wave_number, mobs.keys())
    support_failures = 0
    low_level_failures = 0
    top_tier_only_seconds = 0.0
    allocator_balance_failures = 0
    max_gap_s = 0.0
    max_first_start_s = 0.0
    max_first_nonrat_s = 0.0
    max_rat_only_s = 0.0
    max_trailing_rat_only_s = 0.0
    max_trailing_single_type_s = 0.0
    max_trailing_low_tier_only_s = 0.0
    max_single_type_lull_s = 0.0
    max_low_diversity_lull_s = 0.0
    max_low_level_lane_gap_s = 0.0
    min_concurrent_type_s: float | None = None
    min_triad_concurrency_s: float | None = None
    min_heavy_margin_s: float | None = None
    min_wolf_coverage: float | None = None
    max_wolf_gap_s = 0.0
    max_great_start_after_wolf_s: float | None = None
    min_great_coverage: float | None = None
    max_great_gap_s = 0.0
    min_great_wolf_count_ratio: float | None = None
    max_boar_start_after_wolf_s: float | None = None
    min_boar_coverage: float | None = None
    max_boar_gap_s = 0.0
    min_matted_coverage: float | None = None
    max_matted_gap_s = 0.0
    min_w6_matted_coverage: float | None = None
    max_w6_matted_gap_s = 0.0
    min_great_support_coverage: float | None = None
    max_great_support_gap_s = 0.0
    min_boar_support_coverage: float | None = None
    max_boar_support_gap_s = 0.0
    min_matted_spawned: int | None = None
    min_triad_coverage_ratio: float | None = None
    min_low_level_concurrent_ratio: float | None = None
    examples: list[str] = []
    single_type_lull_example: lull_example | None = None
    low_diversity_lull_example: lull_example | None = None
    support_failure_example: spawn_support_example | None = None
    low_level_failure_example: low_level_stream_example | None = None
    top_tier_only_example: board_presence_example | None = None
    heavy_margin_detail: heavy_margin_example | None = None

    plan_groups = [group for group in wave if "mobs" in group]
    has_pinned_groups = any(
        group_spawn_selector(group) is not None for group in plan_groups
    )
    for sample_index in range(samples):
        rng = random.Random(
            sample_index * 131 + wave_number * 17 + spawn_point_count
        )
        use_counts = [0] * spawn_point_count
        entries: list[dict[str, Any]] = []
        for group_index, group in enumerate(plan_groups):
            mode = group_mode(group)
            if mode == "each" and spawn_point_count > 0:
                # One lane per spawn point; resolve the mob once per group and
                # sample count/interval/delay independently per lane.
                enemy_id = rng.choice(group["mobs"])
                for point_index in range(spawn_point_count):
                    use_counts[point_index] += 1
                    count = rng.randint(
                        group["count"]["min"], group["count"]["max"]
                    )
                    initial_delay_ms = rng.randint(
                        group["initial_delay_ms"]["min"],
                        group["initial_delay_ms"]["max"],
                    )
                    entries.append(
                        {
                            "enemy_id": enemy_id,
                            "count": count,
                            "initial_delay_ms": initial_delay_ms,
                            "spawn_times_s": sample_spawn_times_s(
                                count,
                                initial_delay_ms,
                                group["interval_ms"],
                                rng,
                            ),
                            "point": point_index,
                            "group": group_index,
                        }
                    )
                continue
            # Single mode (or each with zero spawn points): one stream.
            lane = expand_group_sample(group, rng)
            selector = group_spawn_selector(group)
            if spawn_point_count > 0:
                if selector is not None:
                    picked = resolve_spawn_selector_index(selector, layout)
                    use_counts[picked] += 1
                else:
                    minimum_use = min(use_counts)
                    candidates = [
                        index
                        for index, count in enumerate(use_counts)
                        if count == minimum_use
                    ]
                    picked = candidates[rng.randrange(len(candidates))]
                    use_counts[picked] += 1
                lane["point"] = picked
            else:
                lane["point"] = -1
            lane["group"] = group_index
            entries.append(lane)

        if (
            spawn_point_count > 0
            and not has_pinned_groups
            and max(use_counts) - min(use_counts) > 1
        ):
            allocator_balance_failures += 1

        timed_entries: list[dict[str, Any]] = []
        for entry in entries:
            spawn_times_s = entry["spawn_times_s"]
            start_s = spawn_times_s[0]
            last_s = spawn_times_s[-1]
            alive_end_s = last_s + lifetimes.get(entry["enemy_id"], 0.0)
            timed_entries.append(
                {
                    **entry,
                    "start_s": start_s,
                    "last_s": last_s,
                    "alive_end_s": alive_end_s,
                }
            )

        # Spawn-window pacing metrics.
        all_windows = merge_intervals(
            [(entry["start_s"], entry["last_s"]) for entry in timed_entries]
        )
        total_start = all_windows[0][0] if all_windows else 0.0
        total_end = all_windows[-1][1] if all_windows else 0.0
        gap = max(
            (
                max(0.0, next_start - prev_end)
                for (_, prev_end), (next_start, _) in zip(
                    all_windows, all_windows[1:]
                )
            ),
            default=0.0,
        )
        max_gap_s = max(max_gap_s, gap)
        max_first_start_s = max(max_first_start_s, total_start)

        nonrat_windows = merge_intervals(
            [
                (entry["start_s"], entry["last_s"])
                for entry in timed_entries
                if entry["enemy_id"] != "dire_rat"
            ]
        )
        first_nonrat = (
            min(
                (
                    entry["start_s"]
                    for entry in timed_entries
                    if entry["enemy_id"] != "dire_rat"
                ),
                default=99.0,
            )
        )
        max_first_nonrat_s = max(max_first_nonrat_s, first_nonrat)

        rat_windows = merge_intervals(
            [
                (entry["start_s"], entry["last_s"])
                for entry in timed_entries
                if entry["enemy_id"] == "dire_rat"
            ]
        )
        rat_only_pieces = subtract_intervals(rat_windows, nonrat_windows)
        max_rat_only_s = max(
            max_rat_only_s,
            max((end - start for start, end in rat_only_pieces), default=0.0),
        )
        last_nonrat_end = (
            max(end for _, end in nonrat_windows) if nonrat_windows else None
        )
        trailing = (
            max(0.0, total_end - last_nonrat_end)
            if last_nonrat_end is not None
            else 0.0
        )
        max_trailing_rat_only_s = max(max_trailing_rat_only_s, trailing)

        max_trailing_single_type_s = max(
            max_trailing_single_type_s,
            trailing_single_type_seconds(timed_entries, lifetimes),
        )
        max_trailing_low_tier_only_s = max(
            max_trailing_low_tier_only_s,
            trailing_low_tier_only_seconds(timed_entries, lifetimes, top_tier),
        )
        sample_single_lull = max_low_diversity_lull_seconds(
            timed_entries, lifetimes, total_end, 2
        )
        if sample_single_lull > max_single_type_lull_s:
            max_single_type_lull_s = sample_single_lull
            window = longest_low_diversity_lull_window(
                timed_entries, lifetimes, total_end, 2
            )
            if window is not None:
                single_type_lull_example = lull_example(
                    start_s=window[0],
                    end_s=window[1],
                    duration_s=window[2],
                    alive_mobs=window[3],
                    layout_id=layout.layout_id,
                    seed=sample_index,
                )
        sample_low_diversity_lull = max_low_diversity_lull_seconds(
            timed_entries, lifetimes, total_end, 3
        )
        if sample_low_diversity_lull > max_low_diversity_lull_s:
            max_low_diversity_lull_s = sample_low_diversity_lull
            window = longest_low_diversity_lull_window(
                timed_entries, lifetimes, total_end, 3
            )
            if window is not None:
                low_diversity_lull_example = lull_example(
                    start_s=window[0],
                    end_s=window[1],
                    duration_s=window[2],
                    alive_mobs=window[3],
                    layout_id=layout.layout_id,
                    seed=sample_index,
                )
        max_low_level_lane_gap_s = max(
            max_low_level_lane_gap_s,
            max_low_level_lane_gap(
                timed_entries, spawn_point_count, low_level
            ),
        )
        concurrent_type_s = concurrent_type_seconds(
            timed_entries, lifetimes, MIN_CONCURRENT_TYPES
        )
        min_concurrent_type_s = (
            concurrent_type_s
            if min_concurrent_type_s is None
            else min(min_concurrent_type_s, concurrent_type_s)
        )
        triad_s = concurrent_type_seconds(
            timed_entries,
            lifetimes,
            len(TRIAD_CONCURRENCY_MOBS),
            TRIAD_CONCURRENCY_MOBS,
        )
        min_triad_concurrency_s = (
            triad_s
            if min_triad_concurrency_s is None
            else min(min_triad_concurrency_s, triad_s)
        )

        heavy_entries = [
            entry
            for entry in timed_entries
            if entry["enemy_id"] in SUPPORT_REQUIRED_MOBS
        ]
        if heavy_entries:
            last_heavy_entry = max(
                heavy_entries, key=lambda entry: entry["last_s"]
            )
            margin = total_end - last_heavy_entry["last_s"]
            if min_heavy_margin_s is None or margin < min_heavy_margin_s:
                min_heavy_margin_s = margin
                heavy_margin_detail = heavy_margin_example(
                    last_heavy_time_s=last_heavy_entry["last_s"],
                    wave_end_s=total_end,
                    margin_s=margin,
                    last_heavy_mob=last_heavy_entry["enemy_id"],
                    layout_id=layout.layout_id,
                    seed=sample_index,
                )

        # Track coverage / overlap metrics within the wave spawn span.
        span_end_s = total_end
        if span_end_s > 1e-9:
            if wave_number >= CADENCE_FROM_WAVE:
                heavy_window = heavy_window_bounds(timed_entries)
                if (
                    heavy_window is not None
                    and heavy_window[1] > heavy_window[0] + 1e-9
                ):
                    great_sup_cov, great_sup_gap = alive_coverage_between(
                        timed_entries,
                        lifetimes,
                        "great_wolf",
                        heavy_window[0],
                        heavy_window[1],
                    )
                    min_great_support_coverage = (
                        great_sup_cov
                        if min_great_support_coverage is None
                        else min(min_great_support_coverage, great_sup_cov)
                    )
                    max_great_support_gap_s = max(
                        max_great_support_gap_s, great_sup_gap
                    )
                    boar_sup_cov, boar_sup_gap = alive_coverage_between(
                        timed_entries,
                        lifetimes,
                        "boar",
                        heavy_window[0],
                        heavy_window[1],
                    )
                    min_boar_support_coverage = (
                        boar_sup_cov
                        if min_boar_support_coverage is None
                        else min(min_boar_support_coverage, boar_sup_cov)
                    )
                    max_boar_support_gap_s = max(
                        max_boar_support_gap_s, boar_sup_gap
                    )
            wolf_cov, wolf_gap, first_wolf = alive_coverage_stats(
                timed_entries, lifetimes, "wolf", span_end_s
            )
            great_cov, great_gap, first_great = alive_coverage_stats(
                timed_entries, lifetimes, "great_wolf", span_end_s
            )
            boar_cov, boar_gap, first_boar = alive_coverage_stats(
                timed_entries, lifetimes, "boar", span_end_s
            )
            matted_cov, matted_gap, _first_matted = alive_coverage_stats(
                timed_entries, lifetimes, "matted_wolf", span_end_s
            )
            if first_wolf is not None:
                min_wolf_coverage = (
                    wolf_cov
                    if min_wolf_coverage is None
                    else min(min_wolf_coverage, wolf_cov)
                )
                max_wolf_gap_s = max(max_wolf_gap_s, wolf_gap)
                if first_great is not None:
                    delay = max(0.0, first_great - first_wolf)
                    max_great_start_after_wolf_s = (
                        delay
                        if max_great_start_after_wolf_s is None
                        else max(max_great_start_after_wolf_s, delay)
                    )
                    min_great_coverage = (
                        great_cov
                        if min_great_coverage is None
                        else min(min_great_coverage, great_cov)
                    )
                    max_great_gap_s = max(max_great_gap_s, great_gap)
                    spawned_wolf = spawned_count_for_mob(
                        timed_entries, "wolf"
                    )
                    spawned_great = spawned_count_for_mob(
                        timed_entries, "great_wolf"
                    )
                    if spawned_wolf > 0:
                        ratio = spawned_great / spawned_wolf
                        min_great_wolf_count_ratio = (
                            ratio
                            if min_great_wolf_count_ratio is None
                            else min(min_great_wolf_count_ratio, ratio)
                        )
                if first_boar is not None:
                    delay = max(0.0, first_boar - first_wolf)
                    max_boar_start_after_wolf_s = (
                        delay
                        if max_boar_start_after_wolf_s is None
                        else max(max_boar_start_after_wolf_s, delay)
                    )
                    min_boar_coverage = (
                        boar_cov
                        if min_boar_coverage is None
                        else min(min_boar_coverage, boar_cov)
                    )
                    max_boar_gap_s = max(max_boar_gap_s, boar_gap)
                if _first_matted is not None:
                    min_matted_coverage = (
                        matted_cov
                        if min_matted_coverage is None
                        else min(min_matted_coverage, matted_cov)
                    )
                    max_matted_gap_s = max(max_matted_gap_s, matted_gap)
                    if wave_number == 6:
                        w6_window_end = (
                            span_end_s * W6_MATTED_COVERAGE_END_RATIO
                        )
                        w6_cov, w6_gap = alive_coverage_between(
                            timed_entries,
                            lifetimes,
                            "matted_wolf",
                            _first_matted,
                            w6_window_end,
                        )
                        min_w6_matted_coverage = (
                            w6_cov
                            if min_w6_matted_coverage is None
                            else min(min_w6_matted_coverage, w6_cov)
                        )
                        max_w6_matted_gap_s = max(
                            max_w6_matted_gap_s, w6_gap
                        )
            sample_matted = spawned_count_for_mob(timed_entries, "matted_wolf")
            min_matted_spawned = (
                sample_matted
                if min_matted_spawned is None
                else min(min_matted_spawned, sample_matted)
            )
            triad_ratio = (
                concurrent_types_coverage_seconds(
                    timed_entries,
                    lifetimes,
                    len(TRIAD_CONCURRENCY_MOBS),
                    TRIAD_CONCURRENCY_MOBS,
                    span_end_s,
                )
                / span_end_s
            )
            min_triad_coverage_ratio = (
                triad_ratio
                if min_triad_coverage_ratio is None
                else min(min_triad_coverage_ratio, triad_ratio)
            )
            low_ratio = (
                concurrent_types_coverage_seconds(
                    timed_entries,
                    lifetimes,
                    MIN_LOW_LEVEL_CONCURRENT_TYPES,
                    low_level,
                    span_end_s,
                )
                / span_end_s
            )
            min_low_level_concurrent_ratio = (
                low_ratio
                if min_low_level_concurrent_ratio is None
                else min(min_low_level_concurrent_ratio, low_ratio)
            )

        # Alive interval indexes per mob and per low-level spawn point.
        mob_alive: dict[str, tuple[list[tuple[float, float]], list[float]]] = {}
        for mob_id in mobs:
            intervals = [
                (entry["start_s"], entry["alive_end_s"])
                for entry in timed_entries
                if entry["enemy_id"] == mob_id
            ]
            if intervals:
                mob_alive[mob_id] = build_interval_index(intervals)
        low_point_alive: dict[
            int, tuple[list[tuple[float, float]], list[float]]
        ] = {}
        for point_index in range(spawn_point_count):
            intervals = [
                (entry["start_s"], entry["alive_end_s"])
                for entry in timed_entries
                if entry["enemy_id"] in low_level
                and entry["point"] == point_index
            ]
            if intervals:
                low_point_alive[point_index] = build_interval_index(intervals)

        # Check heavy spawn events for composite support + lane concurrency.
        for entry in heavy_entries:
            enemy_id = entry["enemy_id"]
            for time in entry["spawn_times_s"]:
                alive_mobs = {
                    mob_id
                    for mob_id, (merged, starts) in mob_alive.items()
                    if interval_list_has(merged, starts, time)
                }
                alive_mobs.add(enemy_id)
                if not heavy_support_ok(enemy_id, alive_mobs):
                    support_failures += 1
                    if support_failure_example is None:
                        support_failure_example = spawn_support_example(
                            time_s=time,
                            spawned_mob=enemy_id,
                            missing_support=missing_heavy_support(
                                enemy_id, alive_mobs
                            ),
                            layout_id=layout.layout_id,
                            seed=sample_index,
                        )
                    if len(examples) < 5:
                        examples.append(
                            f"seed={sample_index} t={time:.2f}s "
                            f"{enemy_id} missing support "
                            f"({', '.join(sorted(alive_mobs))})"
                        )
                if spawn_point_count >= 2:
                    active_points = sum(
                        1
                        for merged, starts in low_point_alive.values()
                        if interval_list_has(merged, starts, time)
                    )
                    if active_points < 2:
                        low_level_failures += 1
                        if low_level_failure_example is None:
                            low_level_failure_example = low_level_stream_example(
                                time_s=time,
                                spawned_mob=enemy_id,
                                active_streams=active_points,
                                required_streams=2,
                                layout_id=layout.layout_id,
                                seed=sample_index,
                            )
                        if len(examples) < 5:
                            examples.append(
                                f"seed={sample_index} t={time:.2f}s "
                                f"{enemy_id} low-level points={active_points}"
                            )

        # Top-tier-only board time sweep over entry alive intervals.
        events: list[tuple[float, int, bool]] = []
        for entry in timed_entries:
            is_top = entry["enemy_id"] in top_tier
            events.append((entry["start_s"], 1, is_top))
            events.append((entry["alive_end_s"], -1, is_top))
        if events:
            events.sort(key=lambda item: (item[0], item[1]))
            top_alive = 0
            non_top_alive = 0
            sample_top_only = 0.0
            previous_time = events[0][0]
            index = 0
            while index < len(events):
                time = events[index][0]
                if (
                    time > previous_time
                    and top_alive > 0
                    and non_top_alive == 0
                ):
                    sample_top_only += time - previous_time
                while (
                    index < len(events)
                    and abs(events[index][0] - time) < 1e-9
                ):
                    _, delta, is_top = events[index]
                    if is_top:
                        top_alive = max(0, top_alive + delta)
                    else:
                        non_top_alive = max(0, non_top_alive + delta)
                    index += 1
                previous_time = time
            if sample_top_only > top_tier_only_seconds:
                top_tier_only_seconds = sample_top_only
                window = longest_top_tier_only_window(
                    timed_entries, lifetimes, top_tier
                )
                if window is not None:
                    top_tier_only_example = board_presence_example(
                        start_s=window[0],
                        end_s=window[1],
                        duration_s=window[2],
                        alive_mobs=window[3],
                        layout_id=layout.layout_id,
                        seed=sample_index,
                    )

    return wave_sim_result(
        support_failures=support_failures,
        low_level_failures=low_level_failures,
        top_tier_only_seconds=top_tier_only_seconds,
        allocator_balance_failures=allocator_balance_failures,
        max_gap_s=max_gap_s,
        max_first_start_s=max_first_start_s,
        max_first_nonrat_s=max_first_nonrat_s,
        max_rat_only_s=max_rat_only_s,
        max_trailing_rat_only_s=max_trailing_rat_only_s,
        max_trailing_single_type_s=max_trailing_single_type_s,
        max_trailing_low_tier_only_s=max_trailing_low_tier_only_s,
        max_single_type_lull_s=max_single_type_lull_s,
        max_low_diversity_lull_s=max_low_diversity_lull_s,
        max_low_level_lane_gap_s=max_low_level_lane_gap_s,
        min_concurrent_type_s=(
            min_concurrent_type_s if min_concurrent_type_s is not None else 0.0
        ),
        min_triad_concurrency_s=(
            min_triad_concurrency_s
            if min_triad_concurrency_s is not None
            else 0.0
        ),
        min_heavy_margin_s=min_heavy_margin_s,
        min_wolf_coverage=min_wolf_coverage,
        max_wolf_gap_s=max_wolf_gap_s,
        max_great_start_after_wolf_s=max_great_start_after_wolf_s,
        min_great_coverage=min_great_coverage,
        max_great_gap_s=max_great_gap_s,
        min_great_wolf_count_ratio=min_great_wolf_count_ratio,
        max_boar_start_after_wolf_s=max_boar_start_after_wolf_s,
        min_boar_coverage=min_boar_coverage,
        max_boar_gap_s=max_boar_gap_s,
        min_matted_coverage=min_matted_coverage,
        max_matted_gap_s=max_matted_gap_s,
        min_w6_matted_coverage=min_w6_matted_coverage,
        max_w6_matted_gap_s=max_w6_matted_gap_s,
        min_great_support_coverage=min_great_support_coverage,
        max_great_support_gap_s=max_great_support_gap_s,
        min_boar_support_coverage=min_boar_support_coverage,
        max_boar_support_gap_s=max_boar_support_gap_s,
        min_matted_spawned=(
            min_matted_spawned if min_matted_spawned is not None else 0
        ),
        min_triad_coverage_ratio=min_triad_coverage_ratio,
        min_low_level_concurrent_ratio=min_low_level_concurrent_ratio,
        examples=examples,
        single_type_lull_example=single_type_lull_example,
        low_diversity_lull_example=low_diversity_lull_example,
        support_failure_example=support_failure_example,
        low_level_failure_example=low_level_failure_example,
        top_tier_only_example=top_tier_only_example,
        heavy_margin_example=heavy_margin_detail,
    )


def run_checks(
    samples: int,
    template_path: Path = WAVE_TEMPLATE_PATH,
    only_wave: int | None = None,
) -> check_report:
    """Runs wave-template checks, optionally simulating only one wave."""
    errors: list[str] = []
    template = load_json(template_path)
    mobs_doc = load_json(MOBS_PATH)
    mobs = mobs_doc.get("mobs", {})
    if not isinstance(mobs, dict) or not mobs:
        raise ValueError(f"{MOBS_PATH}: missing mobs object")
    rounds = (
        template.get("difficulty_templates", {})
        .get(DIFFICULTY_KEY, {})
        .get("rounds")
    )
    if not isinstance(rounds, list):
        raise ValueError(
            f"{template_path}: missing difficulty_templates.{DIFFICULTY_KEY}.rounds"
        )
    spawn_layouts = load_spawn_layouts()
    spawn_point_counts = sorted({layout.point_count for layout in spawn_layouts})

    validate_frozen_and_structure(rounds, set(mobs.keys()), errors)
    validate_wave_introductions(rounds, errors)
    validate_spawn_point_modes(rounds, errors)
    validate_bounty_caps(rounds, mobs, spawn_point_counts, errors)
    validate_low_level_variety(rounds, mobs, errors)
    validate_retune_timing(rounds, errors)
    validate_modeled_trailing_tails(rounds, errors)
    validate_retune_roster(rounds, spawn_layouts, errors)
    validate_composition_variety(rounds, errors)
    validate_cadence_ladder(rounds, errors)
    validate_spawn_density_escalation(rounds, spawn_layouts, errors)

    wave_numbers = (
        [only_wave]
        if only_wave is not None
        else list(range(1, WAVE_COUNT + 1))
    )
    arrival_models: dict[int, wave_arrival_model] = {
        wave_number: wave_arrival_model_for_wave(
            rounds[wave_number - 1], wave_number
        )
        for wave_number in wave_numbers
    }
    wave_rows: dict[str, list[dict[str, Any]]] = {}
    sim_results: dict[str, dict[int, wave_sim_result]] = {}
    for layout in spawn_layouts:
        spawn_point_count = layout.point_count
        rows: list[dict[str, Any]] = []
        layout_sims: dict[int, wave_sim_result] = {}
        for wave_number in wave_numbers:
            wave = rounds[wave_number - 1]
            groups = [group for group in wave if "mobs" in group]
            expanded_count_lo = 0
            expanded_count_hi = 0
            expanded_entries = 0
            for group in groups:
                multiplier = (
                    spawn_point_count if group_mode(group) == "each" else 1
                )
                expanded_count_lo += group["count"]["min"] * multiplier
                expanded_count_hi += group["count"]["max"] * multiplier
                expanded_entries += multiplier
            bounty_low, bounty_high = wave_bounty_range(
                wave, mobs, spawn_point_count
            )
            duration_s = wave_duration_ms(wave) / 1000.0
            arrival_model = arrival_models[wave_number]
            modeled_duration_s = arrival_model.modeled_duration_s
            spawn_count_mid = (expanded_count_lo + expanded_count_hi) / 2.0
            spawn_rate_mid = (
                spawn_count_mid / modeled_duration_s
                if modeled_duration_s > 1e-9
                else 0.0
            )
            mob_totals = wave_mob_totals(wave, spawn_point_count)
            tri_total = mob_totals.get("triboar", (0, 0))[0]
            dire_total = mob_totals.get("dire_wolf", (0, 0))[0]
            row: dict[str, Any] = {
                "wave": wave_number,
                "groups": len(groups),
                "entries": expanded_entries,
                "count_lo": expanded_count_lo,
                "count_hi": expanded_count_hi,
                "spawn_count_mid": spawn_count_mid,
                "spawn_rate_mid": spawn_rate_mid,
                "tri_total": tri_total,
                "dire_total": dire_total,
                "duration_s": duration_s,
                "modeled_duration_s": modeled_duration_s,
                "arrival_mean_s": (
                    arrival_model.governing.mean_last_s
                    if arrival_model.governing is not None
                    else 0.0
                ),
                "arrival_two_sigma_s": (
                    arrival_model.governing.two_sigma_last_s
                    if arrival_model.governing is not None
                    else 0.0
                ),
                "arrival_max_s": (
                    arrival_model.governing.max_last_s
                    if arrival_model.governing is not None
                    else 0.0
                ),
                "arrival_governing": (
                    f"{arrival_model.governing.group_index}:"
                    f"{'+'.join(arrival_model.governing.mobs)}"
                    if arrival_model.governing is not None
                    else "-"
                ),
                "arrival_tail_s": arrival_model.trailing_tail_s,
                "bounty_mid": wave_bounty_mid(wave, mobs, spawn_point_count),
                "bounty_low": bounty_low,
                "bounty_high": bounty_high,
                "gap_s": 0.0,
                "first_start_s": 0.0,
                "first_nonrat_s": 0.0,
                "rat_only_s": 0.0,
                "trail_s": 0.0,
                "tail1_s": 0.0,
                "tail_low_s": 0.0,
                "single_lull_s": 0.0,
                "lowdiv_lull_s": 0.0,
                "ll_gap_s": 0.0,
                "conc_s": 0.0,
                "triad_s": 0.0,
                "triad_pct": 0.0,
                "llvar_pct": 0.0,
                "wolf_cov": 0.0,
                "wolf_gap": 0.0,
                "great_cov": 0.0,
                "great_gap": 0.0,
                "great_ratio": 0.0,
                "great_delay": 0.0,
                "boar_cov": 0.0,
                "boar_gap": 0.0,
                "boar_delay": 0.0,
                "matted_cov": 0.0,
                "matted_gap": 0.0,
                "w6_matted_cov": 0.0,
                "w6_matted_gap": 0.0,
                "great_support_cov": 0.0,
                "great_support_gap": 0.0,
                "boar_support_cov": 0.0,
                "boar_support_gap": 0.0,
                "matted_spawned": 0,
                "heavy_margin_s": 0.0,
                "support_failures": 0,
                "low_failures": 0,
                "top_only_s": 0.0,
                "allocator_failures": 0,
            }
            if wave_number >= 3:
                sim = simulate_wave(
                    wave, mobs, layout, samples, wave_number
                )
                layout_sims[wave_number] = sim
                row["rat_only_s"] = sim.max_rat_only_s
                row["trail_s"] = sim.max_trailing_rat_only_s
                row["single_lull_s"] = sim.max_single_type_lull_s
                row["lowdiv_lull_s"] = sim.max_low_diversity_lull_s
                if wave_number >= 4:
                    row.update(
                        {
                            "gap_s": sim.max_gap_s,
                            "first_start_s": sim.max_first_start_s,
                            "first_nonrat_s": sim.max_first_nonrat_s,
                            "tail1_s": sim.max_trailing_single_type_s,
                            "tail_low_s": sim.max_trailing_low_tier_only_s,
                            "ll_gap_s": sim.max_low_level_lane_gap_s,
                            "conc_s": sim.min_concurrent_type_s,
                            "triad_s": sim.min_triad_concurrency_s,
                            "triad_pct": (
                                (sim.min_triad_coverage_ratio or 0.0) * 100.0
                            ),
                            "llvar_pct": (
                                (sim.min_low_level_concurrent_ratio or 0.0)
                                * 100.0
                            ),
                            "wolf_cov": (
                                (sim.min_wolf_coverage or 0.0) * 100.0
                            ),
                            "wolf_gap": sim.max_wolf_gap_s,
                            "great_cov": (
                                (sim.min_great_coverage or 0.0) * 100.0
                            ),
                            "great_gap": sim.max_great_gap_s,
                            "great_ratio": (
                                (sim.min_great_wolf_count_ratio or 0.0)
                                * 100.0
                            ),
                            "great_delay": (
                                sim.max_great_start_after_wolf_s or 0.0
                            ),
                            "boar_cov": (
                                (sim.min_boar_coverage or 0.0) * 100.0
                            ),
                            "boar_gap": sim.max_boar_gap_s,
                            "boar_delay": (
                                sim.max_boar_start_after_wolf_s or 0.0
                            ),
                            "matted_cov": (
                                (sim.min_matted_coverage or 0.0) * 100.0
                            ),
                            "matted_gap": sim.max_matted_gap_s,
                            "matted_spawned": sim.min_matted_spawned,
                            "w6_matted_cov": (
                                (sim.min_w6_matted_coverage or 0.0) * 100.0
                            ),
                            "w6_matted_gap": sim.max_w6_matted_gap_s,
                            "great_support_cov": (
                                (sim.min_great_support_coverage or 0.0) * 100.0
                            ),
                            "great_support_gap": sim.max_great_support_gap_s,
                            "boar_support_cov": (
                                (sim.min_boar_support_coverage or 0.0) * 100.0
                            ),
                            "boar_support_gap": sim.max_boar_support_gap_s,
                            "heavy_margin_s": (
                                sim.min_heavy_margin_s
                                if sim.min_heavy_margin_s is not None
                                else 0.0
                            ),
                            "support_failures": sim.support_failures,
                            "low_failures": sim.low_level_failures,
                            "top_only_s": sim.top_tier_only_seconds,
                            "allocator_failures": (
                                sim.allocator_balance_failures
                            ),
                        }
                    )
                prefix = f"layout={layout.layout_id} wave {wave_number}"
                # Wave 3 keeps its existing composition; only its trailing
                # rat spawn run is checked.
                if sim.max_trailing_rat_only_s > MAX_TRAILING_RAT_ONLY_S:
                    errors.append(
                        f"{prefix}: trailing rat-only spawn stretch "
                        f"{sim.max_trailing_rat_only_s:.2f}s "
                        f"(> {MAX_TRAILING_RAT_ONLY_S:.1f}s)"
                    )
                if sim.max_single_type_lull_s > MAX_SINGLE_TYPE_LULL_S:
                    errors.append(
                        f"{prefix}: single-type lull "
                        f"{sim.max_single_type_lull_s:.2f}s "
                        f"(> {MAX_SINGLE_TYPE_LULL_S:.1f}s)"
                    )
                if (
                    sim.max_low_diversity_lull_s
                    > MAX_LOW_DIVERSITY_LULL_S
                ):
                    errors.append(
                        f"{prefix}: low-diversity lull (<3 alive types) "
                        f"{sim.max_low_diversity_lull_s:.2f}s "
                        f"(> {MAX_LOW_DIVERSITY_LULL_S:.1f}s)"
                    )
                if wave_number >= 4:
                    if sim.support_failures:
                        errors.append(
                            f"{prefix}: {sim.support_failures} heavy spawns "
                            f"missing composite support (e.g. {sim.examples[0] if sim.examples else 'n/a'})"
                        )
                    if spawn_point_count >= 2 and sim.low_level_failures:
                        errors.append(
                            f"{prefix}: {sim.low_level_failures} heavy spawns "
                            "with fewer than 2 low-level streams on distinct "
                            "spawn points"
                        )
                    if sim.top_tier_only_seconds > 1e-6:
                        errors.append(
                            f"{prefix}: {sim.top_tier_only_seconds:.2f}s of "
                            "top-tier-only board time"
                        )
                    if sim.allocator_balance_failures:
                        errors.append(
                            f"{prefix}: {sim.allocator_balance_failures} "
                            "samples violated spawn-point use balance"
                        )
                    if sim.max_first_start_s > MAX_FIRST_START_S:
                        errors.append(
                            f"{prefix}: wave starts at "
                            f"{sim.max_first_start_s:.2f}s "
                            f"(> {MAX_FIRST_START_S:.1f}s)"
                        )
                    if sim.max_gap_s > MAX_SPAWN_GAP_S:
                        errors.append(
                            f"{prefix}: max spawn-free gap "
                            f"{sim.max_gap_s:.2f}s "
                            f"(> {MAX_SPAWN_GAP_S:.1f}s)"
                        )
                    if sim.max_first_nonrat_s > MAX_FIRST_NONRAT_S:
                        errors.append(
                            f"{prefix}: first non-rat spawn at "
                            f"{sim.max_first_nonrat_s:.2f}s "
                            f"(> {MAX_FIRST_NONRAT_S:.1f}s)"
                        )
                    if sim.max_rat_only_s > MAX_RAT_ONLY_S:
                        errors.append(
                            f"{prefix}: rat-only stretch "
                            f"{sim.max_rat_only_s:.2f}s "
                            f"(> {MAX_RAT_ONLY_S:.1f}s)"
                        )
                    if (
                        sim.max_low_level_lane_gap_s
                        > MAX_LOW_LEVEL_LANE_GAP_S
                    ):
                        errors.append(
                            f"{prefix}: low-level spawn lane gap "
                            f"{sim.max_low_level_lane_gap_s:.2f}s "
                            f"(> {MAX_LOW_LEVEL_LANE_GAP_S:.1f}s)"
                        )
                    if sim.min_concurrent_type_s < MIN_CONCURRENT_TYPE_S:
                        errors.append(
                            f"{prefix}: minimum time with "
                            f"{MIN_CONCURRENT_TYPES} concurrent mob types "
                            f"{sim.min_concurrent_type_s:.2f}s "
                            f"(< {MIN_CONCURRENT_TYPE_S:.1f}s)"
                        )
                    if sim.min_triad_concurrency_s < MIN_TRIAD_CONCURRENCY_S:
                        errors.append(
                            f"{prefix}: minimum wolf/great_wolf/boar overlap "
                            f"{sim.min_triad_concurrency_s:.2f}s "
                            f"(< {MIN_TRIAD_CONCURRENCY_S:.1f}s)"
                        )
                    if (
                        sim.min_heavy_margin_s is not None
                        and sim.min_heavy_margin_s < MIN_HEAVY_MARGIN_S
                    ):
                        errors.append(
                            f"{prefix}: last heavy spawn margin "
                            f"{sim.min_heavy_margin_s:.2f}s "
                            f"(< {MIN_HEAVY_MARGIN_S:.1f}s)"
                        )
                if wave_number >= 5:
                    if (
                        sim.min_wolf_coverage is None
                        or sim.min_wolf_coverage < MIN_WOLF_COVERAGE
                    ):
                        errors.append(
                            f"{prefix}: wolf alive coverage "
                            f"{(sim.min_wolf_coverage or 0.0) * 100:.1f}% "
                            f"(< {MIN_WOLF_COVERAGE * 100:.0f}%)"
                        )
                    if sim.max_wolf_gap_s > MAX_WOLF_GAP_S:
                        errors.append(
                            f"{prefix}: max wolf alive gap "
                            f"{sim.max_wolf_gap_s:.2f}s "
                            f"(> {MAX_WOLF_GAP_S:.1f}s)"
                        )
                    if (
                        sim.min_great_coverage is None
                        or sim.min_great_coverage < MIN_GREAT_WOLF_COVERAGE
                    ):
                        errors.append(
                            f"{prefix}: great-wolf alive coverage "
                            f"{(sim.min_great_coverage or 0.0) * 100:.1f}% "
                            f"(< {MIN_GREAT_WOLF_COVERAGE * 100:.0f}%)"
                        )
                    if sim.max_great_gap_s > MAX_GREAT_WOLF_GAP_S:
                        errors.append(
                            f"{prefix}: max great-wolf alive gap "
                            f"{sim.max_great_gap_s:.2f}s "
                            f"(> {MAX_GREAT_WOLF_GAP_S:.1f}s)"
                        )
                    if (
                        sim.max_great_start_after_wolf_s is None
                        or sim.max_great_start_after_wolf_s
                        > MAX_GREAT_START_AFTER_WOLF_S
                    ):
                        errors.append(
                            f"{prefix}: great-wolf starts "
                            f"{sim.max_great_start_after_wolf_s or 0.0:.2f}s "
                            f"after first wolf "
                            f"(> {MAX_GREAT_START_AFTER_WOLF_S:.1f}s)"
                        )
                    if (
                        sim.min_great_wolf_count_ratio is None
                        or sim.min_great_wolf_count_ratio
                        < MIN_GREAT_WOLF_COUNT_RATIO
                    ):
                        errors.append(
                            f"{prefix}: great-wolf/wolf spawned-count ratio "
                            f"{(sim.min_great_wolf_count_ratio or 0.0) * 100:.0f}% "
                            f"(< {MIN_GREAT_WOLF_COUNT_RATIO * 100:.0f}%)"
                        )
                    if (
                        sim.min_boar_coverage is None
                        or sim.min_boar_coverage < MIN_BOAR_COVERAGE
                    ):
                        errors.append(
                            f"{prefix}: boar alive coverage "
                            f"{(sim.min_boar_coverage or 0.0) * 100:.1f}% "
                            f"(< {MIN_BOAR_COVERAGE * 100:.0f}%)"
                        )
                    if sim.max_boar_gap_s > MAX_BOAR_GAP_S:
                        errors.append(
                            f"{prefix}: max boar alive gap "
                            f"{sim.max_boar_gap_s:.2f}s "
                            f"(> {MAX_BOAR_GAP_S:.1f}s)"
                        )
                    if (
                        sim.max_boar_start_after_wolf_s is None
                        or sim.max_boar_start_after_wolf_s
                        > MAX_BOAR_START_AFTER_WOLF_S
                    ):
                        errors.append(
                            f"{prefix}: boar starts "
                            f"{sim.max_boar_start_after_wolf_s or 0.0:.2f}s "
                            f"after first wolf "
                            f"(> {MAX_BOAR_START_AFTER_WOLF_S:.1f}s)"
                        )
                    if (
                        sim.min_triad_coverage_ratio is None
                        or sim.min_triad_coverage_ratio
                        < MIN_TRIAD_COVERAGE_RATIO
                    ):
                        errors.append(
                            f"{prefix}: wolf/great_wolf/boar triad coverage "
                            f"{(sim.min_triad_coverage_ratio or 0.0) * 100:.1f}% "
                            f"(< {MIN_TRIAD_COVERAGE_RATIO * 100:.0f}%)"
                        )
                    if (
                        sim.min_low_level_concurrent_ratio is None
                        or sim.min_low_level_concurrent_ratio
                        < MIN_LOW_LEVEL_CONCURRENT_RATIO
                    ):
                        errors.append(
                            f"{prefix}: low-level concurrent-type coverage "
                            f"{(sim.min_low_level_concurrent_ratio or 0.0) * 100:.1f}% "
                            f"(< {MIN_LOW_LEVEL_CONCURRENT_RATIO * 100:.0f}%)"
                        )
                if wave_number >= 8:
                    if (
                        sim.min_matted_coverage is None
                        or sim.min_matted_coverage < MIN_MATTED_COVERAGE
                    ):
                        errors.append(
                            f"{prefix}: matted-wolf alive coverage "
                            f"{(sim.min_matted_coverage or 0.0) * 100:.1f}% "
                            f"(< {MIN_MATTED_COVERAGE * 100:.0f}%)"
                        )
                    if sim.max_matted_gap_s > MAX_MATTED_GAP_S:
                        errors.append(
                            f"{prefix}: max matted-wolf alive gap "
                            f"{sim.max_matted_gap_s:.2f}s "
                            f"(> {MAX_MATTED_GAP_S:.1f}s)"
                        )
                    required_matted = MIN_MATTED_SPAWNED_BY_POINTS.get(
                        spawn_point_count, 50
                    )
                    if sim.min_matted_spawned < required_matted:
                        errors.append(
                            f"{prefix}: matted-wolf spawned count "
                            f"{sim.min_matted_spawned} "
                            f"(< {required_matted})"
                        )
                if wave_number == 6:
                    if (
                        sim.min_w6_matted_coverage is None
                        or sim.min_w6_matted_coverage
                        < W6_MATTED_MIN_COVERAGE
                    ):
                        errors.append(
                            f"{prefix}: wave 6 matted-wolf late-wave "
                            f"coverage "
                            f"{(sim.min_w6_matted_coverage or 0.0) * 100:.1f}% "
                            f"(< {W6_MATTED_MIN_COVERAGE * 100:.0f}%)"
                        )
                    if sim.max_w6_matted_gap_s > MAX_MATTED_GAP_S:
                        errors.append(
                            f"{prefix}: wave 6 matted-wolf late-wave gap "
                            f"{sim.max_w6_matted_gap_s:.2f}s "
                            f"(> {MAX_MATTED_GAP_S:.1f}s)"
                        )
                if wave_number >= CADENCE_FROM_WAVE:
                    if (
                        sim.min_great_support_coverage is None
                        or sim.min_great_support_coverage
                        < MIN_SUPPORT_TRACK_COVERAGE
                    ):
                        errors.append(
                            f"{prefix}: great-wolf heavy-window support "
                            f"coverage "
                            f"{(sim.min_great_support_coverage or 0.0) * 100:.1f}% "
                            f"(< {MIN_SUPPORT_TRACK_COVERAGE * 100:.0f}%)"
                        )
                    if sim.max_great_support_gap_s > MAX_SUPPORT_TRACK_GAP_S:
                        errors.append(
                            f"{prefix}: great-wolf heavy-window support gap "
                            f"{sim.max_great_support_gap_s:.2f}s "
                            f"(> {MAX_SUPPORT_TRACK_GAP_S:.1f}s)"
                        )
                    if (
                        sim.min_boar_support_coverage is None
                        or sim.min_boar_support_coverage
                        < MIN_SUPPORT_TRACK_COVERAGE
                    ):
                        errors.append(
                            f"{prefix}: boar heavy-window support coverage "
                            f"{(sim.min_boar_support_coverage or 0.0) * 100:.1f}% "
                            f"(< {MIN_SUPPORT_TRACK_COVERAGE * 100:.0f}%)"
                        )
                    if sim.max_boar_support_gap_s > MAX_SUPPORT_TRACK_GAP_S:
                        errors.append(
                            f"{prefix}: boar heavy-window support gap "
                            f"{sim.max_boar_support_gap_s:.2f}s "
                            f"(> {MAX_SUPPORT_TRACK_GAP_S:.1f}s)"
                        )
            rows.append(row)
        wave_rows[layout.layout_id] = rows
        sim_results[layout.layout_id] = layout_sims

    if only_wave is not None:
        errors = [
            error
            for error in errors
            if error_wave_number(error) in (None, only_wave)
        ]
    return check_report(
        errors=errors,
        wave_rows=wave_rows,
        spawn_layouts=spawn_layouts,
        arrival_models=arrival_models,
        sim_results=sim_results,
    )


def print_run_arrivals(report: check_report) -> None:
    """Prints detailed modeled two-sigma arrival calculations per run."""
    print("\n--- modeled run arrivals (worst start/count, CLT over intervals) ---")
    header = (
        f"{'Wave':>4} {'Grp':>3} {'Mobs':>22} {'Mode':>6} "
        f"{'Start':>6} {'Cnt':>4} {'IntMs':>11} {'Mean':>6} "
        f"{'Sigma':>6} {'TwoSig':>7} {'Max':>7}"
    )
    print(header)
    print("-" * len(header))
    for wave_number in sorted(report.arrival_models):
        model = report.arrival_models[wave_number]
        for run in model.runs:
            interval_ms = (
                f"{run.interval_min_s * 1000:.0f}-"
                f"{run.interval_max_s * 1000:.0f}"
            )
            print(
                f"{wave_number:>4} {run.group_index:>3} "
                f"{'+'.join(run.mobs):>22} {run.mode:>6} "
                f"{run.start_max_s:>5.1f}s {run.count_max:>4} "
                f"{interval_ms:>11} {run.mean_last_s:>6.1f} "
                f"{run.sigma_s:>6.2f} {run.two_sigma_last_s:>7.1f} "
                f"{run.max_last_s:>7.1f}"
            )


def print_failures_or_ok(report: check_report) -> None:
    """Prints the shared failure block or success line."""
    if report.errors:
        print(f"\nFAILED ({len(report.errors)} issue(s)):", file=sys.stderr)
        for error in report.errors:
            print(f"  - {error}", file=sys.stderr)
    else:
        print("\nOK: all wave template progression checks passed")


def error_wave_number(error: str) -> int | None:
    """Returns the wave number named by an error, if any."""
    match = re.search(r"\bwave (\d+)\b", error)
    if match is None:
        return None
    wave_number = int(match.group(1))
    if 1 <= wave_number <= WAVE_COUNT:
        return wave_number
    return None


# category, label, regex (value + optional limit), unit, limit kind
WAVE_ISSUE_PATTERNS: list[tuple[str, str, str, str, str]] = [
    ("Lulls", "Single-type lull", r"single-type lull (?P<value>[\d.]+)s \(> (?P<limit>[\d.]+)s\)", "s", "max"),
    ("Lulls", "Low-diversity lull", r"low-diversity lull .*?(?P<value>[\d.]+)s \(> (?P<limit>[\d.]+)s\)", "s", "max"),
    ("Support", "Heavy spawns missing composite support", r"(?P<value>\d+) heavy spawns missing composite support", "count", ""),
    ("Support", "Heavy spawns with fewer than 2 low-level streams", r"(?P<value>\d+) heavy spawns with fewer than 2 low-level streams", "count", ""),
    ("Support", "Top-tier-only board time", r"(?P<value>[\d.]+)s of top-tier-only board time", "s", "target"),
    ("Support", "Great-wolf heavy-window support coverage", r"great-wolf heavy-window support coverage (?P<value>[\d.]+)% \(< (?P<limit>[\d.]+)%\)", "%", "min"),
    ("Support", "Great-wolf heavy-window support gap", r"great-wolf heavy-window support gap (?P<value>[\d.]+)s \(> (?P<limit>[\d.]+)s\)", "s", "max"),
    ("Support", "Boar heavy-window support coverage", r"boar heavy-window support coverage (?P<value>[\d.]+)% \(< (?P<limit>[\d.]+)%\)", "%", "min"),
    ("Support", "Boar heavy-window support gap", r"boar heavy-window support gap (?P<value>[\d.]+)s \(> (?P<limit>[\d.]+)s\)", "s", "max"),
    ("Tails", "Trailing rat-only stretch", r"trailing rat-only spawn stretch (?P<value>[\d.]+)s \(> (?P<limit>[\d.]+)s\)", "s", "max"),
    ("Tails", "Modeled trailing two-sigma tail", r"trailing two-sigma tail (?P<value>[\d.]+)s \(> (?P<limit>[\d.]+)s\)", "s", "max"),
    ("Timing", "Modeled duration outside target", r"modeled duration (?P<value>[\d.]+)s outside", "s", ""),
    ("Timing", "Last heavy spawn margin", r"last heavy spawn margin (?P<value>[\d.]+)s \(< (?P<limit>[\d.]+)s\)", "s", "min"),
    ("Timing", "Wave start delay", r"wave starts at (?P<value>[\d.]+)s \(> (?P<limit>[\d.]+)s\)", "s", "max"),
    ("Timing", "Maximum spawn-free gap", r"max spawn-free gap (?P<value>[\d.]+)s \(> (?P<limit>[\d.]+)s\)", "s", "max"),
    ("Timing", "First non-rat spawn", r"first non-rat spawn at (?P<value>[\d.]+)s \(> (?P<limit>[\d.]+)s\)", "s", "max"),
    ("Timing", "Rat-only stretch", r"rat-only stretch (?P<value>[\d.]+)s \(> (?P<limit>[\d.]+)s\)", "s", "max"),
    ("Timing", "Low-level spawn lane gap", r"low-level spawn lane gap (?P<value>[\d.]+)s \(> (?P<limit>[\d.]+)s\)", "s", "max"),
    ("Pacing", "Minimum time with 4 concurrent mob types", r"minimum time with 4 concurrent mob types (?P<value>[\d.]+)s \(< (?P<limit>[\d.]+)s\)", "s", "min"),
    ("Pacing", "Minimum wolf/great_wolf/boar overlap", r"minimum wolf/great_wolf/boar overlap (?P<value>[\d.]+)s \(< (?P<limit>[\d.]+)s\)", "s", "min"),
    ("Coverage", "Wolf alive coverage", r"wolf alive coverage (?P<value>[\d.]+)% \(< (?P<limit>[\d.]+)%\)", "%", "min"),
    ("Coverage", "Max wolf alive gap", r"max wolf alive gap (?P<value>[\d.]+)s \(> (?P<limit>[\d.]+)s\)", "s", "max"),
    ("Coverage", "Great-wolf alive coverage", r"great-wolf alive coverage (?P<value>[\d.]+)% \(< (?P<limit>[\d.]+)%\)", "%", "min"),
    ("Coverage", "Max great-wolf alive gap", r"max great-wolf alive gap (?P<value>[\d.]+)s \(> (?P<limit>[\d.]+)s\)", "s", "max"),
    ("Coverage", "Great-wolf start after first wolf", r"great-wolf starts (?P<value>[\d.]+)s after first wolf \(> (?P<limit>[\d.]+)s\)", "s", "max"),
    ("Coverage", "Great-wolf/wolf spawned-count ratio", r"great-wolf/wolf spawned-count ratio (?P<value>[\d.]+)% \(< (?P<limit>[\d.]+)%\)", "%", "min"),
    ("Coverage", "Boar alive coverage", r"boar alive coverage (?P<value>[\d.]+)% \(< (?P<limit>[\d.]+)%\)", "%", "min"),
    ("Coverage", "Max boar alive gap", r"max boar alive gap (?P<value>[\d.]+)s \(> (?P<limit>[\d.]+)s\)", "s", "max"),
    ("Coverage", "Boar start after first wolf", r"boar starts (?P<value>[\d.]+)s after first wolf \(> (?P<limit>[\d.]+)s\)", "s", "max"),
    ("Coverage", "Wolf/great_wolf/boar triad coverage", r"wolf/great_wolf/boar triad coverage (?P<value>[\d.]+)% \(< (?P<limit>[\d.]+)%\)", "%", "min"),
    ("Coverage", "Low-level concurrent-type coverage", r"low-level concurrent-type coverage (?P<value>[\d.]+)% \(< (?P<limit>[\d.]+)%\)", "%", "min"),
    ("Coverage", "Matted-wolf alive coverage", r"matted-wolf alive coverage (?P<value>[\d.]+)% \(< (?P<limit>[\d.]+)%\)", "%", "min"),
    ("Coverage", "Max matted-wolf alive gap", r"max matted-wolf alive gap (?P<value>[\d.]+)s \(> (?P<limit>[\d.]+)s\)", "s", "max"),
    ("Coverage", "Matted-wolf spawned count", r"matted-wolf spawned count (?P<value>\d+) \(< (?P<limit>\d+)\)", "count", "min"),
    ("Coverage", "Wave 6 matted-wolf late-wave coverage", r"wave 6 matted-wolf late-wave coverage (?P<value>[\d.]+)% \(< (?P<limit>[\d.]+)%\)", "%", "min"),
    ("Coverage", "Wave 6 matted-wolf late-wave gap", r"wave 6 matted-wolf late-wave gap (?P<value>[\d.]+)s \(> (?P<limit>[\d.]+)s\)", "s", "max"),
    ("Pacing", "Samples violating spawn-point use balance", r"(?P<value>\d+) samples violated spawn-point use balance", "count", ""),
]


def format_issue_value(values: list[float], unit: str) -> str:
    """Formats observed issue values as a compact single value or range."""
    if not values:
        return ""
    unique = sorted(set(values))
    if unit == "%":
        body = (
            f"{unique[0]:.1f}%"
            if len(unique) == 1
            else f"{unique[0]:.1f}–{unique[-1]:.1f}%"
        )
    elif unit == "s":
        body = (
            f"{unique[0]:.1f} s"
            if len(unique) == 1
            else f"{unique[0]:.1f}–{unique[-1]:.1f} s"
        )
    elif unit == "count":
        body = (
            f"{unique[0]:.0f}"
            if len(unique) == 1
            else f"{unique[0]:.0f}–{unique[-1]:.0f}"
        )
    else:
        body = str(unique[0]) if len(unique) == 1 else f"{unique[0]}–{unique[-1]}"
    return body


def layout_display_name(
    layout: spawn_layout,
    include_lane_order: bool = False,
) -> str:
    """Returns a human-friendly map layout label."""
    label = f"{layout.point_count}-spawn-point map"
    if include_lane_order:
        label += (
            f" (shortest lane {layout.shortest_index + 1}, "
            f"longest lane {layout.longest_index + 1})"
        )
    return label


def describe_layout_selection(
    report: check_report,
    layout_ids: set[str],
) -> str:
    """Describes affected layouts without exposing internal IDs."""
    layouts = [
        layout
        for layout in report.spawn_layouts
        if layout.layout_id in layout_ids
    ]
    if not layouts:
        return f"{len(layout_ids)} layout(s)"
    if len(layouts) == len(report.spawn_layouts):
        return f"all {len(layouts)} simulated layouts"
    point_counts = [layout.point_count for layout in layouts]
    if len(set(point_counts)) == 1:
        point_count = point_counts[0]
        all_of_count = [
            layout
            for layout in report.spawn_layouts
            if layout.point_count == point_count
        ]
        if len(layouts) == len(all_of_count):
            return f"all {len(layouts)} {point_count}-spawn-point maps"
    variant_needed = len(point_counts) != len(set(point_counts))
    return ", ".join(
        layout_display_name(layout, variant_needed) for layout in layouts
    )


def example_layout_label(
    report: check_report,
    affected_layout_ids: set[str],
    example_layout_id: str,
) -> str:
    """Names the layout used by one concrete example."""
    layout = next(
        (
            candidate
            for candidate in report.spawn_layouts
            if candidate.layout_id == example_layout_id
        ),
        None,
    )
    if layout is None:
        return "a simulated map"
    all_same_count = [
        candidate
        for candidate in report.spawn_layouts
        if candidate.point_count == layout.point_count
    ]
    include_lane_order = (
        len(all_same_count) > 1
        and any(candidate.layout_id not in affected_layout_ids for candidate in all_same_count)
    )
    return f"a {layout_display_name(layout, include_lane_order)}"


def format_mob_list(mobs: tuple[str, ...]) -> str:
    """Formats mob IDs as a readable English list."""
    names = list(mobs)
    if not names:
        return "no mobs"
    if len(names) == 1:
        return names[0]
    if len(names) == 2:
        return f"{names[0]} and {names[1]}"
    return f"{', '.join(names[:-1])}, and {names[-1]}"


def print_wave_issues(report: check_report, wave_number: int) -> None:
    """Prints actionable, grouped diagnostics for one wave."""
    wave_errors = [
        error
        for error in report.errors
        if error_wave_number(error) == wave_number
    ]
    global_errors = [
        error
        for error in report.errors
        if error_wave_number(error) is None
    ]
    if not wave_errors:
        print(f"Wave {wave_number} — OK")
        if global_errors:
            print(f"Global issues: {len(global_errors)} (not included)")
        else:
            print("Global issues: none")
        return

    sim_by_layout = {
        layout_id: wave_map[wave_number]
        for layout_id, wave_map in report.sim_results.items()
        if wave_number in wave_map
    }
    blocks: list[tuple[str, list[str]]] = []
    covered_fragments = (
        "single-type lull",
        "low-diversity lull",
        "heavy spawns missing composite support",
        "heavy spawns with fewer than 2 low-level streams",
        "top-tier-only board time",
        "last heavy spawn margin",
    )

    def add_sim_block(
        title: str,
        predicate,
        value_of,
        unit: str,
        limit_text: str,
        render_example,
    ) -> None:
        selected = [
            (layout_id, sim)
            for layout_id, sim in sim_by_layout.items()
            if predicate(sim)
        ]
        if not selected:
            return
        values = [value_of(sim) for _, sim in selected]
        affected_ids = {layout_id for layout_id, _ in selected}
        lines = [
            f"{format_issue_value(values, unit)}"
            f"{' per layout' if unit == 'count' else ''}"
            f"{limit_text}; affecting {describe_layout_selection(report, affected_ids)}."
        ]
        for layout_id, sim in selected:
            example_text = render_example(layout_id, sim, affected_ids)
            if example_text:
                lines.append(example_text)
                break
        blocks.append((title, lines))

    # Missing composite support.
    add_sim_block(
        "Heavy spawns are missing required support",
        lambda sim: sim.support_failures > 0,
        lambda sim: float(sim.support_failures),
        "count",
        "",
        lambda layout_id, sim, affected: (
            (
                f"Example on {example_layout_label(report, affected, layout_id)} "
                f"at {sim.support_failure_example.time_s:.2f}s: a "
                f"{sim.support_failure_example.spawned_mob} spawned with missing "
                f"support: {'; '.join(sim.support_failure_example.missing_support)}."
            )
            if sim.support_failure_example is not None
            else ""
        ),
    )
    # Insufficient distinct low-level streams.
    add_sim_block(
        "Some heavy spawns had too few low-level streams",
        lambda sim: sim.low_level_failures > 0,
        lambda sim: float(sim.low_level_failures),
        "count",
        "",
        lambda layout_id, sim, affected: (
            (
                f"Example on {example_layout_label(report, affected, layout_id)} "
                f"at {sim.low_level_failure_example.time_s:.2f}s: a "
                f"{sim.low_level_failure_example.spawned_mob} spawned with "
                f"{sim.low_level_failure_example.active_streams} active low-level "
                f"stream(s); {sim.low_level_failure_example.required_streams} "
                "distinct streams are required."
            )
            if sim.low_level_failure_example is not None
            else ""
        ),
    )

    def lull_block(
        title: str,
        predicate,
        value_of,
        example_of,
        single_type: bool,
    ) -> None:
        selected = [
            (layout_id, sim)
            for layout_id, sim in sim_by_layout.items()
            if predicate(sim)
        ]
        if not selected:
            return
        affected_ids = {layout_id for layout_id, _ in selected}
        worst_layout, worst_sim = max(
            selected, key=lambda item: value_of(item[1])
        )
        limit = (
            MAX_SINGLE_TYPE_LULL_S
            if single_type
            else MAX_LOW_DIVERSITY_LULL_S
        )
        lines = [
            f"Worst: {value_of(worst_sim):.1f} s "
            f"(limit {limit:.1f} s); "
            f"affecting {describe_layout_selection(report, affected_ids)}."
        ]
        example = example_of(worst_layout, worst_sim)
        if example is not None:
            layout_label = example_layout_label(
                report, affected_ids, worst_layout
            )
            mobs = format_mob_list(example.alive_mobs)
            if single_type or len(example.alive_mobs) == 1:
                subject = (
                    f"the only mob type alive was {mobs}"
                    if len(example.alive_mobs) == 1
                    else f"the only mob types alive were {mobs}"
                )
            else:
                subject = f"the alive mob types were {mobs}"
            lines.append(
                f"On {layout_label}, {subject} from "
                f"{example.start_s:.1f}s to {example.end_s:.1f}s."
            )
        blocks.append((title, lines))

    lull_block(
        "Long stretches with only one mob type",
        lambda sim: sim.max_single_type_lull_s > MAX_SINGLE_TYPE_LULL_S,
        lambda sim: sim.max_single_type_lull_s,
        lambda _layout_id, sim: sim.single_type_lull_example,
        True,
    )
    lull_block(
        "Long stretches with fewer than three mob types",
        lambda sim: sim.max_low_diversity_lull_s > MAX_LOW_DIVERSITY_LULL_S,
        lambda sim: sim.max_low_diversity_lull_s,
        lambda _layout_id, sim: sim.low_diversity_lull_example,
        False,
    )

    # Top-tier-only board time.
    selected_top = [
        (layout_id, sim)
        for layout_id, sim in sim_by_layout.items()
        if sim.top_tier_only_seconds > 1e-6
    ]
    if selected_top:
        values = [sim.top_tier_only_seconds for _, sim in selected_top]
        affected_ids = {layout_id for layout_id, _ in selected_top}
        worst_layout, worst_sim = max(
            selected_top, key=lambda item: item[1].top_tier_only_seconds
        )
        lines = [
            f"{format_issue_value(values, 's')} (allowed 0 s); "
            f"affecting {describe_layout_selection(report, affected_ids)}."
        ]
        example = worst_sim.top_tier_only_example
        if example is not None:
            lines.append(
                f"On {example_layout_label(report, affected_ids, worst_layout)}, "
                f"only {format_mob_list(example.alive_mobs)} "
                f"{'was' if len(example.alive_mobs) == 1 else 'were'} alive "
                f"from {example.start_s:.1f}s to {example.end_s:.1f}s."
            )
        blocks.append(("Board time with only top-tier units", lines))

    # Last heavy spawn margin.
    selected_margin = [
        (layout_id, sim)
        for layout_id, sim in sim_by_layout.items()
        if sim.min_heavy_margin_s is not None
        and sim.min_heavy_margin_s < MIN_HEAVY_MARGIN_S
    ]
    if selected_margin:
        values = [float(sim.min_heavy_margin_s) for _, sim in selected_margin]
        affected_ids = {layout_id for layout_id, _ in selected_margin}
        worst_layout, worst_sim = min(
            selected_margin, key=lambda item: item[1].min_heavy_margin_s or 0.0
        )
        lines = [
            f"{format_issue_value(values, 's')} (minimum {MIN_HEAVY_MARGIN_S:.1f} s); "
            f"affecting {describe_layout_selection(report, affected_ids)}."
        ]
        example = worst_sim.heavy_margin_example
        if example is not None:
            lines.append(
                f"On {example_layout_label(report, affected_ids, worst_layout)}, "
                f"the last heavy spawn ({example.last_heavy_mob}) is at "
                f"{example.last_heavy_time_s:.1f}s and the wave ends at "
                f"{example.wave_end_s:.1f}s."
            )
        blocks.append(("Last heavy spawn is too close to the wave end", lines))

    # Remaining static/coverage/other wave errors keep grouped numeric output.
    remaining_errors = [
        error
        for error in wave_errors
        if not any(fragment in error for fragment in covered_fragments)
    ]
    group_stats: dict[tuple[str, str, str, str], dict[str, Any]] = {}
    for error in remaining_errors:
        matched: tuple[str, str, str, str, str] | None = None
        value: float | None = None
        limit: float | None = None
        for category, label, pattern, unit, limit_kind in WAVE_ISSUE_PATTERNS:
            match = re.search(pattern, error)
            if match is None:
                continue
            matched = (category, label, unit, limit_kind, "")
            value = float(match.group("value"))
            if "limit" in match.groupdict() and match.group("limit") is not None:
                limit = float(match.group("limit"))
            break
        if matched is None:
            body = error
            body_match = re.search(r"wave \d+[^:]*:\s*(.*)", error)
            if body_match:
                body = body_match.group(1)
            body = re.sub(r"\(e\.g\..*?\)$", "", body).strip()
            body = re.sub(r"\bseed=\d+\s*", "", body)
            key = ("Other issues", body, "", "")
            label = body
            unit = ""
            limit_kind = ""
        else:
            category, label, unit, limit_kind, _ = matched
            key = (category, label, unit, limit_kind)
            if limit_kind == "target" and limit is None:
                limit = 0.0
        stats = group_stats.setdefault(
            key,
            {"count": 0, "values": [], "layouts": set(), "limit": limit},
        )
        stats["count"] += 1
        if value is not None:
            stats["values"].append(value)
        if limit is not None:
            stats["limit"] = limit
        layout_match = re.search(r"layout=([^\s]+)", error)
        if layout_match:
            stats["layouts"].add(layout_match.group(1))
    for key, stats in group_stats.items():
        _, label, unit, limit_kind = key
        value_text = format_issue_value(stats["values"], unit)
        limit = stats["limit"]
        limit_text = ""
        if limit is not None:
            if limit_kind == "max":
                limit_text = (
                    f" (limit {limit:g} {unit})"
                    if unit != "%"
                    else f" (limit {limit:g}%)"
                )
            elif limit_kind == "min":
                if unit == "%":
                    limit_text = f" (minimum {limit:g}%)"
                elif unit == "count":
                    limit_text = f" (minimum {limit:g})"
                else:
                    limit_text = f" (minimum {limit:g} {unit})"
            elif limit_kind == "target":
                limit_text = (
                    f" (allowed {limit:g} {unit})"
                    if unit != "%"
                    else f" (allowed {limit:g}%)"
                )
        line = ""
        if value_text:
            line = (
                f"{value_text} per layout"
                if unit == "count"
                else value_text
            )
            line += limit_text
        else:
            line = label
        if stats["layouts"]:
            line += (
                f"; affecting "
                f"{describe_layout_selection(report, stats['layouts'])}."
            )
        blocks.append((label, [line]))

    observed_layout_ids = set(sim_by_layout)
    for error in wave_errors:
        layout_match = re.search(r"layout=([^\s]+)", error)
        if layout_match:
            observed_layout_ids.add(layout_match.group(1))
    total_layouts = max(len(report.spawn_layouts), len(observed_layout_ids))
    print(
        f"Wave {wave_number} — FAIL ({len(wave_errors)} issue(s) across "
        f"{total_layouts} layouts)"
    )
    for index, (title, lines) in enumerate(blocks, start=1):
        print(f"\n{index}. {title}")
        for line in lines:
            print(f"   {line}")
    print()
    if global_errors:
        print(f"Global issues: {len(global_errors)} (not included)")
    else:
        print("Global issues: none")

def print_wave_status(report: check_report) -> None:
    """Prints only one OK/FAIL verdict per wave plus a global line."""
    issue_counts: dict[int, int] = {
        wave_number: 0
        for wave_number in range(1, WAVE_COUNT + 1)
    }
    global_count = 0
    for error in report.errors:
        wave_number = error_wave_number(error)
        if wave_number is None:
            global_count += 1
        else:
            issue_counts[wave_number] += 1
    for wave_number in range(1, WAVE_COUNT + 1):
        count = issue_counts[wave_number]
        if count:
            print(f"Wave {wave_number:>2}  FAIL ({count} issue(s))")
        else:
            print(f"Wave {wave_number:>2}  OK")
    if global_count:
        print(f"Global   FAIL ({global_count} issue(s))")
    else:
        print("Global   OK")


def print_wave_summary(report: check_report) -> None:
    """Prints one compact modeled-arrival row per wave."""
    print("TD wave modeled-arrival summary")
    header = (
        f"{'Wave':>4} {'Dur':>7} {'ArrMean':>7} {'Arr2s':>6} "
        f"{'Gov':>17} {'Tail2s':>6}"
    )
    print(header)
    print("-" * len(header))
    first_layout_rows: dict[int, dict[str, Any]] = {}
    if report.spawn_layouts:
        rows = report.wave_rows.get(report.spawn_layouts[0].layout_id, [])
        first_layout_rows = {int(row["wave"]): row for row in rows}
    for wave_number in sorted(report.arrival_models):
        model = report.arrival_models[wave_number]
        row = first_layout_rows.get(wave_number)
        duration_text = f"{row['duration_s']:.1f}s" if row else "-"
        governing = model.governing
        gov_text = (
            f"{governing.group_index}:{'+'.join(governing.mobs)}"
            if governing is not None
            else "-"
        )
        mean_text = f"{governing.mean_last_s:.1f}" if governing else "-"
        two_sigma_text = (
            f"{governing.two_sigma_last_s:.1f}" if governing else "-"
        )
        tail_text = (
            f"{model.trailing_tail_s:.1f}"
            if model.trailing_tail_s is not None
            else "-"
        )
        print(
            f"{wave_number:>4} {duration_text:>7} {mean_text:>7} "
            f"{two_sigma_text:>6} {gov_text:>17} {tail_text:>6}"
        )


def print_report(
    report: check_report,
    samples: int,
    show_runs: bool = False,
    mode: str = "full",
    wave_number: int | None = None,
) -> None:
    """Prints the selected report mode and any invariant failures."""
    if mode == "wave" and wave_number is not None:
        print_wave_issues(report, wave_number)
        return
    if mode == "errors_only":
        print_failures_or_ok(report)
        return
    if mode == "status":
        print_wave_status(report)
        return
    if mode == "summary":
        print_wave_summary(report)
        if show_runs:
            print_run_arrivals(report)
        print_failures_or_ok(report)
        return
    print(
        f"TD wave progression check "
        f"({samples} samples/wave, reference path {REFERENCE_PATH_PX:.0f}px, "
        f"kill-zone fraction {KILL_ZONE_PATH_FRACTION:.2f}, "
        f"spawn layouts {[layout.layout_id for layout in report.spawn_layouts]})"
    )
    header = (
        f"{'Wave':>4} {'Grps':>4} {'Entries':>7} {'Count':>9} {'Cnt/s':>5} "
        f"{'Dur':>7} {'ArrMean':>7} {'Arr2s':>6} {'Gov':>17} {'Tail2s':>6} "
        f"{'BountyMin':>9} {'Gap':>5} {'1stNR':>6} {'RatOnly':>7} {'Trail':>5} "
        f"{'Tail1':>5} {'TLow':>5} {'Lull1':>5} {'Lull3':>5} "
        f"{'LLGap':>5} {'Conc':>5} {'Triad':>5} "
        f"{'HMarg':>6} {'Sup':>4} {'Low':>4} {'TopOnly':>7}"
    )
    track_header = (
        f"{'Wave':>4} {'Wolf%':>6} {'Wgap':>5} {'Great%':>6} {'Ggap':>5} "
        f"{'G/W%':>5} {'GDel':>5} {'Boar%':>6} {'Bgap':>5} {'BDel':>5} "
        f"{'Triad%':>6} {'LL3%':>5} {'Matt%':>6} {'Mgap':>5} {'MattN':>5} "
        f"{'GSup%':>6} {'GGap':>5} {'BSup%':>6} {'BGap':>5} "
        f"{'Tri':>4} {'Dire':>4}"
    )
    for layout in report.spawn_layouts:
        print(
            f"\n--- layout: {layout.layout_id} "
            f"(spawn points: {layout.point_count}, "
            f"shortest: {layout.shortest_index + 1}, "
            f"longest: {layout.longest_index + 1}) ---"
        )
        print(header)
        print("-" * len(header))
        for row in report.wave_rows[layout.layout_id]:
            tail_text = (
                f"{row['arrival_tail_s']:.1f}"
                if row["arrival_tail_s"] is not None
                else "-"
            )
            print(
                f"{row['wave']:>4} {row['groups']:>4} {row['entries']:>7} "
                f"{row['count_lo']:>4}-{row['count_hi']:<4} "
                f"{row['spawn_rate_mid']:>5.2f} "
                f"{row['duration_s']:>6.1f}s "
                f"{row['arrival_mean_s']:>7.1f} "
                f"{row['arrival_two_sigma_s']:>6.1f} "
                f"{row['arrival_governing']:>17} "
                f"{tail_text:>6} "
                f"{row['bounty_low']:>9.0f} "
                f"{row['gap_s']:>5.1f} {row['first_nonrat_s']:>6.1f} "
                f"{row['rat_only_s']:>7.1f} {row['trail_s']:>5.1f} "
                f"{row['tail1_s']:>5.1f} {row['tail_low_s']:>5.1f} "
                f"{row['single_lull_s']:>5.1f} {row['lowdiv_lull_s']:>5.1f} "
                f"{row['ll_gap_s']:>5.1f} {row['conc_s']:>5.1f} "
                f"{row['triad_s']:>5.1f} "
                f"{row['heavy_margin_s']:>6.1f} "
                f"{row['support_failures']:>4} {row['low_failures']:>4} "
                f"{row['top_only_s']:>7.2f}"
            )
        print(f"\n--- tracks (layout: {layout.layout_id}) ---")
        print(track_header)
        print("-" * len(track_header))
        for row in report.wave_rows[layout.layout_id]:
            print(
                f"{row['wave']:>4} {row['wolf_cov']:>6.1f} "
                f"{row['wolf_gap']:>5.1f} {row['great_cov']:>6.1f} "
                f"{row['great_gap']:>5.1f} {row['great_ratio']:>5.0f} "
                f"{row['great_delay']:>5.1f} {row['boar_cov']:>6.1f} "
                f"{row['boar_gap']:>5.1f} {row['boar_delay']:>5.1f} "
                f"{row['triad_pct']:>6.1f} {row['llvar_pct']:>5.1f} "
                f"{row['matted_cov']:>6.1f} {row['matted_gap']:>5.1f} "
                f"{row['matted_spawned']:>5} "
                f"{row['great_support_cov']:>6.1f} "
                f"{row['great_support_gap']:>5.1f} "
                f"{row['boar_support_cov']:>6.1f} "
                f"{row['boar_support_gap']:>5.1f} "
                f"{row['tri_total']:>4} {row['dire_total']:>4}"
            )
    if show_runs:
        print_run_arrivals(report)
    print(
        "\nDur = hard-max last spawn; ArrMean/Arr2s = governing run's mean/"
        "two-sigma modeled last arrival; Gov = governing group:mobs; "
        "Tail2s = modeled two-sigma trailing tail"
    )
    print(
        "\nBountyMin = conservative minimum nominal bounty; Sup = composite "
        "support failures, Low = low-level lane concurrency failures, "
        "TopOnly = max top-tier-only board seconds, Conc = min time with >=4 "
        "concurrent mob types, Triad = min wolf/great_wolf/boar overlap, "
        "Tail1/TLow = worst trailing single-type/low-tier-only seconds, "
        "LLGap = worst low-level lane spawn gap"
    )
    print(
        "Tracks: Wolf/Great/Boar/Matt% = worst effective-alive coverage of "
        "the wave spawn span, gap = worst alive gap, G/W% = worst "
        "great-wolf/wolf spawned-count ratio, GDel/BDel = worst start delay "
        "after first wolf, Triad% = wolf+great_wolf+boar overlap coverage, "
        "LL3% = >=3 concurrent low-level types coverage, MattN = minimum "
        "spawned matted wolves, GSup/BSup and GGap/BGap = worst heavy-window "
        "great-wolf/boar support coverage and alive gap, Tri/Dire = expanded "
        "minimum wave totals, Cnt/s = expanded midpoint spawns per second"
    )
    print_failures_or_ok(report)


def resolve_sample_count(requested: int | None, mode: str) -> int:
    """Resolves the sample count, with summary defaulting to one."""
    if requested is not None:
        return requested
    if mode == "summary":
        return 1
    return DEFAULT_SAMPLES


def main() -> int:
    """CLI entry point."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--samples",
        type=int,
        default=None,
        help=(
            f"samples per wave per layout (default {DEFAULT_SAMPLES}; "
            "--summary defaults to 1)"
        ),
    )
    parser.add_argument(
        "--template-path",
        type=Path,
        default=WAVE_TEMPLATE_PATH,
        help="wave template JSON path (default: shipped game config)",
    )
    view_group = parser.add_mutually_exclusive_group()
    view_group.add_argument(
        "--summary",
        action="store_true",
        help="print only the compact wave summary and failures",
    )
    view_group.add_argument(
        "--errors-only",
        action="store_true",
        help="print only the failure list or success line",
    )
    view_group.add_argument(
        "--status",
        action="store_true",
        help="print one OK/FAIL verdict per wave plus a global line",
    )
    view_group.add_argument(
        "--wave",
        type=int,
        metavar="N",
        help="print a grouped issue summary for one wave (1-13)",
    )
    parser.add_argument(
        "--runs",
        action="store_true",
        help="print per-run modeled last-arrival calculations",
    )
    args = parser.parse_args()
    if args.runs and (args.errors_only or args.status or args.wave is not None):
        parser.error(
            "--runs cannot be combined with --errors-only, --status, or --wave"
        )
    mode = (
        "summary"
        if args.summary
        else "errors_only"
        if args.errors_only
        else "status"
        if args.status
        else "wave"
        if args.wave is not None
        else "full"
    )
    if args.wave is not None and not 1 <= args.wave <= WAVE_COUNT:
        print(
            f"error: --wave must be between 1 and {WAVE_COUNT}",
            file=sys.stderr,
        )
        return 1
    samples = resolve_sample_count(args.samples, mode)
    if samples <= 0:
        print("error: --samples must be positive", file=sys.stderr)
        return 1
    try:
        report = run_checks(
            samples,
            args.template_path,
            only_wave=args.wave if mode == "wave" else None,
        )
    except Exception as exc:  # noqa: BLE001 - report file/parse errors cleanly
        print(f"error: {exc}", file=sys.stderr)
        return 1
    print_report(
        report,
        samples,
        show_runs=args.runs,
        mode=mode,
        wave_number=args.wave,
    )
    return 0 if not report.errors else 1


if __name__ == "__main__":
    raise SystemExit(main())
