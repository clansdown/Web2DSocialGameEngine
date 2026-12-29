#!/usr/bin/env python3
"""
Tower Defense general wave-template progression + spawn-point checker.

Verifies `game/config/tower_defense/wave_templates.json` (difficulty template
"1") against the wave progression rules:

- interval floors per unit (no group may spawn faster than its floor);
- grouping rules (single-mob W1-W4, allowed mixed sets W5-6/W7+, solo
  matted_wolf/triboar/dire_wolf);
- frozen wave 1 / wave 2 / wave 3 canonical snapshots;
- wave-relative low-level classification: great_wolf becomes low-level on
  wave 4 (matted_wolf debut) and boar on wave 6 (triboar debut);
- expected first appearance waves and intro spacing (matted_wolf W4,
  triboar W6, dire_wolf W7; each continues through W13);
- W5+ every group containing a low-level mob uses `spawn_point_mode: "each"`;
- `spawn_point_mode: "each"` expansion on 2- and 3-spawn-point Great Wolf maps
  with independently sampled per-lane count/interval/delay and biased
  least-used spawn-point allocation;
- per-unit progression W3-W13 (typical effective group size non-decreasing,
  typical interval non-increasing; "each" effective size counts all lanes on
  the largest spawn-point map);
- strictly increasing wave duration and non-decreasing median bounty below
  the per-wave cap (1000) for every modeled spawn-point count, with W13
  escalation preserved;
- effective-lifetime heuristic (half the reference crossing path to represent
  reaching the kill zone) for support/board-presence checks;
- sampled composite support, dynamic low-level lane concurrency on distinct
  spawn points, multi-type concurrency, wolf/great_wolf/boar triad overlap,
  and no trailing solitary/low-tier-only tail;
- pacing (no dead-air gaps, prompt first non-rat spawn, bounded rat-only
  stretches, no solitary rat tail, heavy margin), no top-tier-only board
  seconds, and per-spawn-point low-level spawn coverage.

Board lifetime is approximated with a reference path length of 2000 px
(within the 1828-4045 px routes of the Great Wolf Marche maps) so support is
required even on the shorter routes; effective alive time is half that crossing
time because earlier runs are normally killed before reaching the exit.

Usage:
    python3 tools/td_wave_progression_check.py [--samples N] [--template-path FILE]

Exits 0 on success, 1 on any invariant breach.
"""

from __future__ import annotations

import argparse
import bisect
import hashlib
import json
import random
import sys
from dataclasses import dataclass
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

# Pacing / coverage thresholds (W5+).
MAX_FIRST_START_S: float = 2.0
MAX_SPAWN_GAP_S: float = 3.0
MAX_FIRST_NONRAT_S: float = 20.0
MAX_RAT_ONLY_S: float = 15.0
MAX_TRAILING_RAT_ONLY_S: float = 3.0
MAX_TRAILING_SINGLE_TYPE_S: float = 3.0
MAX_TRAILING_LOW_TIER_ONLY_S: float = 3.0
MAX_LOW_LEVEL_LANE_GAP_S: float = 8.0
MIN_HEAVY_MARGIN_S: float = 5.0
MIN_CONCURRENT_TYPES: int = 4
MIN_CONCURRENT_TYPE_S: float = 20.0
MIN_TRIAD_CONCURRENCY_S: float = 15.0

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
    1: "73830f99743b31a59ba06669dfa22d0a1a2dd69920ba2a1164343890f9e660f2",
    2: "29d9efeea370996300f60747c5df0803ac3ccedb2bdb7efe2d48807c7402aa15",
    3: "11079c6c47078eba6601c970520c059d62d5fd1861cd90d0299c8b383f86af78",
}

# Low-level mobs appear from all spawn points once the wave reaches their
# "low-level from" wave. Great_wolf becomes low-level when matted_wolf debuts
# (W4); boar becomes low-level when triboar debuts (W6).
LOW_LEVEL_FROM_WAVE: dict[str, int] = {
    "dire_rat": 1,
    "wolf": 1,
    "great_wolf": 4,
    "boar": 6,
}

EXPECTED_FIRST_WAVE: dict[str, int] = {
    "matted_wolf": 4,
    "triboar": 6,
    "dire_wolf": 7,
}

INTRO_MIN_INTERVAL_MS: dict[str, int] = {
    "matted_wolf": 10000,
    "triboar": 12000,
}

SUPPORT_REQUIRED_MOBS: frozenset[str] = frozenset(
    {"boar", "matted_wolf", "triboar", "dire_wolf"}
)
TRIAD_CONCURRENCY_MOBS: frozenset[str] = frozenset(
    {"wolf", "great_wolf", "boar"}
)
SOLO_ONLY_MOBS: frozenset[str] = frozenset(
    {"matted_wolf", "triboar", "dire_wolf"}
)
ALLOWED_MULTI_WAVE_5_6: frozenset[str] = frozenset(
    {"dire_rat", "wolf", "great_wolf"}
)
ALLOWED_MULTI_WAVE_7_PLUS: frozenset[str] = frozenset(
    {"dire_rat", "wolf", "great_wolf", "boar"}
)


@dataclass
class check_report:
    errors: list[str]
    wave_rows: dict[int, list[dict[str, Any]]]
    spawn_point_counts: list[int]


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
    max_low_level_lane_gap_s: float
    min_concurrent_type_s: float
    min_triad_concurrency_s: float
    min_heavy_margin_s: float | None
    examples: list[str]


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
    return True


def load_spawn_point_counts() -> list[int]:
    """Collects unique spawn-point counts from Great Wolf Marche maps."""
    counts: set[int] = set()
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
                if isinstance(spawn_points, list) and spawn_points:
                    counts.add(len(spawn_points))
    except Exception:
        counts = set()
    if not counts:
        counts = {2, 3}
    return sorted(counts)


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
                elif wave_index <= 6:
                    if not set(mobs).issubset(ALLOWED_MULTI_WAVE_5_6):
                        errors.append(
                            f"wave {wave_index}[{group_index}]: mixed group "
                            f"{mobs} not allowed on waves 5-6"
                        )
                else:
                    if not set(mobs).issubset(ALLOWED_MULTI_WAVE_7_PLUS):
                        errors.append(
                            f"wave {wave_index}[{group_index}]: mixed group "
                            f"{mobs} not allowed on waves 7+"
                        )
            if set(mobs) & SOLO_ONLY_MOBS and len(mobs) > 1:
                errors.append(
                    f"wave {wave_index}[{group_index}]: high-tier mob must "
                    f"stay in a solo group: {mobs}"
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

        min_intro_interval = INTRO_MIN_INTERVAL_MS.get(mob_id)
        if min_intro_interval is None:
            continue
        wave = rounds[expected_wave - 1] if expected_wave <= len(rounds) else []
        if not isinstance(wave, list):
            continue
        for group_index, group in enumerate(wave):
            if not isinstance(group, dict):
                continue
            mobs = group.get("mobs")
            if not isinstance(mobs, list) or mob_id not in mobs:
                continue
            interval = group.get("interval_ms")
            if not isinstance(interval, dict):
                continue
            interval_min = interval.get("min", 0)
            if int(interval_min) < min_intro_interval:
                errors.append(
                    f"introduction {mob_id}: wave {expected_wave} group "
                    f"{group_index} interval min {interval_min}ms < intro "
                    f"spacing {min_intro_interval}ms"
                )


def validate_spawn_point_modes(
    rounds: list[list[dict[str, Any]]],
    errors: list[str],
) -> None:
    """Checks W5+ low-level groups expand to every spawn point."""
    for wave_number in range(5, min(WAVE_COUNT, len(rounds)) + 1):
        wave = rounds[wave_number - 1]
        if not isinstance(wave, list):
            continue
        low_level = low_level_mobs_for_wave(wave_number)
        for group_index, group in enumerate(wave):
            if not isinstance(group, dict):
                continue
            mobs = group.get("mobs")
            if not isinstance(mobs, list):
                continue
            if not set(mobs) & low_level:
                continue
            if group_mode(group) != "each":
                errors.append(
                    f"wave {wave_number}[{group_index}] {mobs}: low-level "
                    "group must use spawn_point_mode 'each'"
                )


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


def wave_duration_ms(wave: list[dict[str, Any]]) -> float:
    """Returns the maximum possible last-spawn time in milliseconds."""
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


def validate_progression(
    rounds: list[list[dict[str, Any]]],
    mobs: dict[str, Any],
    spawn_point_counts: list[int],
    errors: list[str],
) -> None:
    """Checks per-unit progression, duration, and bounty pacing."""
    max_spawn_points = max(spawn_point_counts)
    for mob_id in sorted(INTERVAL_FLOORS_MS.keys()):
        rows: list[tuple[int, float, float, float]] = []
        for wave_number in range(3, WAVE_COUNT + 1):
            wave = rounds[wave_number - 1]
            groups = [
                group
                for group in wave
                if "mobs" in group and group["mobs"] == [mob_id]
            ]
            if not groups:
                continue
            typical_size = sum(
                (
                    (group["count"]["min"] + group["count"]["max"]) / 2.0
                    * (max_spawn_points if group_mode(group) == "each" else 1)
                )
                for group in groups
            ) / len(groups)
            typical_imin = sum(
                group["interval_ms"]["min"] for group in groups
            ) / len(groups)
            typical_imax = sum(
                group["interval_ms"]["max"] for group in groups
            ) / len(groups)
            rows.append(
                (wave_number, typical_size, typical_imin, typical_imax)
            )
        if not rows:
            continue
        for prev, cur in zip(rows, rows[1:]):
            prev_wave, prev_size, prev_imin, prev_imax = prev
            wave, size, imin, imax = cur
            if size < prev_size - 1e-9:
                errors.append(
                    f"progression {mob_id}: typical effective group size "
                    f"drops from {prev_size:.1f} (W{prev_wave}) to "
                    f"{size:.1f} (W{wave})"
                )
            if imin > prev_imin + 1e-9:
                errors.append(
                    f"progression {mob_id}: min interval rises from "
                    f"{prev_imin:.0f}ms (W{prev_wave}) to {imin:.0f}ms (W{wave})"
                )
            if imax > prev_imax + 1e-9:
                errors.append(
                    f"progression {mob_id}: max interval rises from "
                    f"{prev_imax:.0f}ms (W{prev_wave}) to {imax:.0f}ms (W{wave})"
                )

    durations: list[tuple[int, float]] = []
    for wave_number in range(2, WAVE_COUNT + 1):
        wave = rounds[wave_number - 1]
        durations.append((wave_number, wave_duration_ms(wave)))
    for prev, cur in zip(durations, durations[1:]):
        if cur[1] <= prev[1] + 1e-9:
            errors.append(
                f"pacing: wave {cur[0]} duration {cur[1] / 1000:.2f}s not "
                f"longer than wave {prev[0]} ({prev[1] / 1000:.2f}s)"
            )

    for spawn_point_count in spawn_point_counts:
        bounties: list[tuple[int, float]] = []
        for wave_number in range(2, WAVE_COUNT + 1):
            wave = rounds[wave_number - 1]
            bounties.append(
                (
                    wave_number,
                    wave_bounty_mid(wave, mobs, spawn_point_count),
                )
            )
        for prev, cur in zip(bounties, bounties[1:]):
            if cur[1] < prev[1] - 1e-9:
                errors.append(
                    f"pacing ({spawn_point_count}pt): wave {cur[0]} median "
                    f"bounty {cur[1]:.0f} below wave {prev[0]} ({prev[1]:.0f})"
                )
        for wave_number, bounty in bounties:
            if wave_number >= 3 and bounty >= BOUNTY_CAP:
                errors.append(
                    f"pacing ({spawn_point_count}pt): wave {wave_number} median "
                    f"bounty {bounty:.0f} reaches/exceeds cap {BOUNTY_CAP:.0f}"
                )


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


def heavy_support_ok(mob_id: str, alive: set[str]) -> bool:
    """Returns whether the board composition satisfies a heavy unit's support."""
    if mob_id == "boar":
        return "dire_rat" in alive and (
            "wolf" in alive or "great_wolf" in alive
        )
    if mob_id == "matted_wolf":
        return "dire_rat" in alive and (
            "boar" in alive or "great_wolf" in alive
        )
    if mob_id == "triboar":
        return (
            "dire_rat" in alive
            and ("matted_wolf" in alive or "boar" in alive)
            and ("great_wolf" in alive or "wolf" in alive)
        )
    if mob_id == "dire_wolf":
        return (
            "dire_rat" in alive
            and (
                "triboar" in alive
                or "matted_wolf" in alive
                or "boar" in alive
            )
            and "great_wolf" in alive
            and "wolf" in alive
        )
    return True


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


def expand_group_sample(
    group: dict[str, Any],
    rng: random.Random,
) -> dict[str, Any]:
    """Samples one lane of a template group."""
    return {
        "enemy_id": rng.choice(group["mobs"]),
        "count": rng.randint(group["count"]["min"], group["count"]["max"]),
        "interval_ms": rng.randint(
            group["interval_ms"]["min"], group["interval_ms"]["max"]
        ),
        "initial_delay_ms": rng.randint(
            group["initial_delay_ms"]["min"],
            group["initial_delay_ms"]["max"],
        ),
    }


def simulate_wave(
    wave: list[dict[str, Any]],
    mobs: dict[str, Any],
    spawn_point_count: int,
    samples: int,
    wave_number: int,
) -> wave_sim_result:
    """Samples resolved schedules for a wave and aggregates invariants."""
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
    max_low_level_lane_gap_s = 0.0
    min_concurrent_type_s: float | None = None
    min_triad_concurrency_s: float | None = None
    min_heavy_margin_s: float | None = None
    examples: list[str] = []

    plan_groups = [group for group in wave if "mobs" in group]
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
                    entries.append(
                        {
                            "enemy_id": enemy_id,
                            "count": rng.randint(
                                group["count"]["min"], group["count"]["max"]
                            ),
                            "interval_ms": rng.randint(
                                group["interval_ms"]["min"],
                                group["interval_ms"]["max"],
                            ),
                            "initial_delay_ms": rng.randint(
                                group["initial_delay_ms"]["min"],
                                group["initial_delay_ms"]["max"],
                            ),
                            "point": point_index,
                            "group": group_index,
                        }
                    )
                continue
            # Single mode (or each with zero spawn points): one stream.
            lane = expand_group_sample(group, rng)
            if spawn_point_count > 0:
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

        if spawn_point_count > 0 and (
            max(use_counts) - min(use_counts) > 1
        ):
            allocator_balance_failures += 1

        timed_entries: list[dict[str, Any]] = []
        for entry in entries:
            start_s = entry["initial_delay_ms"] / 1000.0
            interval_s = entry["interval_ms"] / 1000.0
            last_s = start_s + (entry["count"] - 1) * interval_s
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
            margin = total_end - max(
                entry["last_s"] for entry in heavy_entries
            )
            min_heavy_margin_s = (
                margin
                if min_heavy_margin_s is None
                else min(min_heavy_margin_s, margin)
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
            interval_s = entry["interval_ms"] / 1000.0
            for spawn_index in range(entry["count"]):
                time = entry["start_s"] + spawn_index * interval_s
                alive_mobs = {
                    mob_id
                    for mob_id, (merged, starts) in mob_alive.items()
                    if interval_list_has(merged, starts, time)
                }
                alive_mobs.add(enemy_id)
                if not heavy_support_ok(enemy_id, alive_mobs):
                    support_failures += 1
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
            previous_time = events[0][0]
            index = 0
            while index < len(events):
                time = events[index][0]
                if (
                    time > previous_time
                    and top_alive > 0
                    and non_top_alive == 0
                ):
                    top_tier_only_seconds += time - previous_time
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
        examples=examples,
    )


def run_checks(
    samples: int,
    template_path: Path = WAVE_TEMPLATE_PATH,
) -> check_report:
    """Runs all wave-template checks and returns a structured report."""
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
    spawn_point_counts = load_spawn_point_counts()

    validate_frozen_and_structure(rounds, set(mobs.keys()), errors)
    validate_wave_introductions(rounds, errors)
    validate_spawn_point_modes(rounds, errors)
    validate_progression(rounds, mobs, spawn_point_counts, errors)

    wave_rows: dict[int, list[dict[str, Any]]] = {}
    for spawn_point_count in spawn_point_counts:
        rows: list[dict[str, Any]] = []
        for wave_number in range(1, WAVE_COUNT + 1):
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
            row: dict[str, Any] = {
                "wave": wave_number,
                "groups": len(groups),
                "entries": expanded_entries,
                "count_lo": expanded_count_lo,
                "count_hi": expanded_count_hi,
                "duration_s": wave_duration_ms(wave) / 1000.0,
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
                "ll_gap_s": 0.0,
                "conc_s": 0.0,
                "triad_s": 0.0,
                "heavy_margin_s": 0.0,
                "support_failures": 0,
                "low_failures": 0,
                "top_only_s": 0.0,
                "allocator_failures": 0,
            }
            if wave_number >= 5:
                sim = simulate_wave(
                    wave, mobs, spawn_point_count, samples, wave_number
                )
                row.update(
                    {
                        "gap_s": sim.max_gap_s,
                        "first_start_s": sim.max_first_start_s,
                        "first_nonrat_s": sim.max_first_nonrat_s,
                        "rat_only_s": sim.max_rat_only_s,
                        "trail_s": sim.max_trailing_rat_only_s,
                        "tail1_s": sim.max_trailing_single_type_s,
                        "tail_low_s": sim.max_trailing_low_tier_only_s,
                        "ll_gap_s": sim.max_low_level_lane_gap_s,
                        "conc_s": sim.min_concurrent_type_s,
                        "triad_s": sim.min_triad_concurrency_s,
                        "heavy_margin_s": (
                            sim.min_heavy_margin_s
                            if sim.min_heavy_margin_s is not None
                            else 0.0
                        ),
                        "support_failures": sim.support_failures,
                        "low_failures": sim.low_level_failures,
                        "top_only_s": sim.top_tier_only_seconds,
                        "allocator_failures": sim.allocator_balance_failures,
                    }
                )
                prefix = f"spawn_points={spawn_point_count} wave {wave_number}"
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
                        f"{prefix}: {sim.allocator_balance_failures} samples "
                        "violated spawn-point use balance"
                    )
                if sim.max_first_start_s > MAX_FIRST_START_S:
                    errors.append(
                        f"{prefix}: wave starts at {sim.max_first_start_s:.2f}s "
                        f"(> {MAX_FIRST_START_S:.1f}s)"
                    )
                if sim.max_gap_s > MAX_SPAWN_GAP_S:
                    errors.append(
                        f"{prefix}: max spawn-free gap {sim.max_gap_s:.2f}s "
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
                        f"{prefix}: rat-only stretch {sim.max_rat_only_s:.2f}s "
                        f"(> {MAX_RAT_ONLY_S:.1f}s)"
                    )
                if sim.max_trailing_rat_only_s > MAX_TRAILING_RAT_ONLY_S:
                    errors.append(
                        f"{prefix}: trailing rat-only stretch "
                        f"{sim.max_trailing_rat_only_s:.2f}s "
                        f"(> {MAX_TRAILING_RAT_ONLY_S:.1f}s)"
                    )
                if sim.max_trailing_single_type_s > MAX_TRAILING_SINGLE_TYPE_S:
                    errors.append(
                        f"{prefix}: trailing single-type tail "
                        f"{sim.max_trailing_single_type_s:.2f}s "
                        f"(> {MAX_TRAILING_SINGLE_TYPE_S:.1f}s)"
                    )
                if (
                    sim.max_trailing_low_tier_only_s
                    > MAX_TRAILING_LOW_TIER_ONLY_S
                ):
                    errors.append(
                        f"{prefix}: trailing low-tier-only tail "
                        f"{sim.max_trailing_low_tier_only_s:.2f}s "
                        f"(> {MAX_TRAILING_LOW_TIER_ONLY_S:.1f}s)"
                    )
                if sim.max_low_level_lane_gap_s > MAX_LOW_LEVEL_LANE_GAP_S:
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
            rows.append(row)
        wave_rows[spawn_point_count] = rows

    return check_report(
        errors=errors,
        wave_rows=wave_rows,
        spawn_point_counts=spawn_point_counts,
    )


def print_report(report: check_report, samples: int) -> None:
    """Prints the per-wave metrics and any invariant failures."""
    print(
        f"TD wave progression check "
        f"({samples} samples/wave, reference path {REFERENCE_PATH_PX:.0f}px, "
        f"kill-zone fraction {KILL_ZONE_PATH_FRACTION:.2f}, "
        f"spawn point counts {report.spawn_point_counts})"
    )
    header = (
        f"{'Wave':>4} {'Grps':>4} {'Entries':>7} {'Count':>9} {'Dur':>7} "
        f"{'Bounty':>8} {'Gap':>5} {'1stNR':>6} {'RatOnly':>7} {'Trail':>5} "
        f"{'Tail1':>5} {'TLow':>5} {'LLGap':>5} {'Conc':>5} {'Triad':>5} "
        f"{'HMarg':>6} {'Sup':>4} {'Low':>4} {'TopOnly':>7}"
    )
    for spawn_point_count in report.spawn_point_counts:
        print(f"\n--- spawn points: {spawn_point_count} ---")
        print(header)
        print("-" * len(header))
        for row in report.wave_rows[spawn_point_count]:
            print(
                f"{row['wave']:>4} {row['groups']:>4} {row['entries']:>7} "
                f"{row['count_lo']:>4}-{row['count_hi']:<4} "
                f"{row['duration_s']:>6.1f}s {row['bounty_mid']:>8.0f} "
                f"{row['gap_s']:>5.1f} {row['first_nonrat_s']:>6.1f} "
                f"{row['rat_only_s']:>7.1f} {row['trail_s']:>5.1f} "
                f"{row['tail1_s']:>5.1f} {row['tail_low_s']:>5.1f} "
                f"{row['ll_gap_s']:>5.1f} {row['conc_s']:>5.1f} "
                f"{row['triad_s']:>5.1f} "
                f"{row['heavy_margin_s']:>6.1f} "
                f"{row['support_failures']:>4} {row['low_failures']:>4} "
                f"{row['top_only_s']:>7.2f}"
            )
    print(
        "\nSup = composite support failures, Low = low-level lane "
        "concurrency failures, TopOnly = top-tier-only board seconds, "
        "Conc = min time with >=4 concurrent mob types, Triad = min "
        "wolf/great_wolf/boar overlap, Tail1/TLow = worst trailing "
        "single-type/low-tier-only seconds, LLGap = worst low-level lane "
        "spawn gap"
    )
    if report.errors:
        print(f"\nFAILED ({len(report.errors)} issue(s)):", file=sys.stderr)
        for error in report.errors:
            print(f"  - {error}", file=sys.stderr)
    else:
        print("\nOK: all wave template progression checks passed")


def main() -> int:
    """CLI entry point."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--samples",
        type=int,
        default=DEFAULT_SAMPLES,
        help=f"samples per wave per spawn-point count (default {DEFAULT_SAMPLES})",
    )
    parser.add_argument(
        "--template-path",
        type=Path,
        default=WAVE_TEMPLATE_PATH,
        help="wave template JSON path (default: shipped game config)",
    )
    args = parser.parse_args()
    if args.samples <= 0:
        print("error: --samples must be positive", file=sys.stderr)
        return 1
    try:
        report = run_checks(args.samples, args.template_path)
    except Exception as exc:  # noqa: BLE001 - report file/parse errors cleanly
        print(f"error: {exc}", file=sys.stderr)
        return 1
    print_report(report, args.samples)
    return 0 if not report.errors else 1


if __name__ == "__main__":
    raise SystemExit(main())
