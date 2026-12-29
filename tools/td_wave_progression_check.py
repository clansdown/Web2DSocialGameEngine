#!/usr/bin/env python3
"""
Tower Defense general wave-template progression + spawn-point checker.

Verifies `game/config/tower_defense/wave_templates.json` (difficulty template
"1") against the wave progression rules:

- interval floors per unit (no group may spawn faster than its floor);
- grouping rules (single-mob W1-W4, allowed mixed sets W5-6/W7+, solo
  matted_wolf/triboar/dire_wolf);
- frozen wave 1 / wave 2 canonical snapshots;
- `spawn_point_mode: "each"` expansion on 2- and 3-spawn-point Great Wolf maps
  with independently sampled per-lane count/interval/delay and biased
  least-used spawn-point allocation;
- per-unit progression W3-W13 (typical effective group size non-decreasing,
  typical interval non-increasing; "each" effective size counts all lanes on
  the largest spawn-point map);
- strictly increasing wave duration and non-decreasing median bounty below
  the per-wave cap (1000), with W13 escalation preserved;
- sampled support coverage, low-level lane concurrency on distinct spawn
  points, pacing (no dead-air gaps, prompt first non-rat spawn, bounded
  rat-only stretches, no solitary rat tail, heavy margin), and no heavy-only
  board seconds.

Board lifetime is approximated with a reference path length of 2000 px
(within the 1828-4045 px routes of the Great Wolf Marche maps) so support is
required even on the shorter routes.

Usage:
    python3 tools/td_wave_progression_check.py [--samples N]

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
from typing import Any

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
DEFAULT_SAMPLES: int = 2000
BOUNTY_CAP: float = 1000.0

# Pacing / coverage thresholds (W5+).
MAX_FIRST_START_S: float = 2.0
MAX_SPAWN_GAP_S: float = 3.0
MAX_FIRST_NONRAT_S: float = 20.0
MAX_RAT_ONLY_S: float = 15.0
MAX_TRAILING_RAT_ONLY_S: float = 3.0
MIN_HEAVY_MARGIN_S: float = 5.0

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
}

HEAVY_MOBS: frozenset[str] = frozenset(
    {"boar", "matted_wolf", "triboar", "dire_wolf"}
)
LOW_LEVEL_MOBS: frozenset[str] = frozenset({"dire_rat"})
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
    heavy_only_seconds: float
    allocator_balance_failures: int
    max_gap_s: float
    max_first_start_s: float
    max_first_nonrat_s: float
    max_rat_only_s: float
    max_trailing_rat_only_s: float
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
        has_each_rat: bool = False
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
            if group_mode(group) == "each" and "dire_rat" in mobs:
                has_each_rat = True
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
        if 5 <= wave_index <= 13 and not has_each_rat:
            errors.append(
                f"wave {wave_index}: must contain at least one "
                "spawn_point_mode='each' dire_rat group"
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


def mob_reward_total(mobs: dict[str, Any], mob_id: str) -> float:
    """Returns a mob's reward including recursive spawn_on_death rewards."""
    visited: set[str] = set()

    def total(current_id: str) -> float:
        if current_id in visited:
            return 0.0
        visited.add(current_id)
        entry = mobs.get(current_id, {})
        amount = float(entry.get("reward_gold", 0))
        for spawned_id in entry.get("spawn_on_death") or []:
            if isinstance(spawned_id, str):
                amount += total(spawned_id)
        return amount

    return total(mob_id)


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
    bounties: list[tuple[int, float]] = []
    for wave_number in range(2, WAVE_COUNT + 1):
        wave = rounds[wave_number - 1]
        durations.append((wave_number, wave_duration_ms(wave)))
        bounties.append(
            (
                wave_number,
                wave_bounty_mid(wave, mobs, max_spawn_points),
            )
        )
    for prev, cur in zip(durations, durations[1:]):
        if cur[1] <= prev[1] + 1e-9:
            errors.append(
                f"pacing: wave {cur[0]} duration {cur[1] / 1000:.2f}s not "
                f"longer than wave {prev[0]} ({prev[1] / 1000:.2f}s)"
            )
    for prev, cur in zip(bounties, bounties[1:]):
        if cur[1] < prev[1] - 1e-9:
            errors.append(
                f"pacing: wave {cur[0]} median bounty {cur[1]:.0f} below "
                f"wave {prev[0]} ({prev[1]:.0f})"
            )
    for wave_number, bounty in bounties:
        if wave_number >= 3 and bounty >= BOUNTY_CAP:
            errors.append(
                f"pacing: wave {wave_number} median bounty {bounty:.0f} "
                f"reaches/exceeds cap {BOUNTY_CAP:.0f} "
                f"({max_spawn_points}-point maps)"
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
    lifetimes: dict[str, float] = {
        mob_id: REFERENCE_PATH_PX / (float(entry.get("speed", 1.0)) * 60.0)
        for mob_id, entry in mobs.items()
    }
    support_failures = 0
    low_level_failures = 0
    heavy_only_seconds = 0.0
    allocator_balance_failures = 0
    max_gap_s = 0.0
    max_first_start_s = 0.0
    max_first_nonrat_s = 0.0
    max_rat_only_s = 0.0
    max_trailing_rat_only_s = 0.0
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

        heavy_entries = [
            entry for entry in timed_entries if entry["enemy_id"] in HEAVY_MOBS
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
                if entry["enemy_id"] in LOW_LEVEL_MOBS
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

        # Heavy-only board time sweep over entry alive intervals.
        events: list[tuple[float, int, bool]] = []
        for entry in timed_entries:
            is_heavy = entry["enemy_id"] in HEAVY_MOBS
            events.append((entry["start_s"], 1, is_heavy))
            events.append((entry["alive_end_s"], -1, is_heavy))
        if events:
            events.sort(key=lambda item: (item[0], item[1]))
            heavy_alive = 0
            non_heavy_alive = 0
            previous_time = events[0][0]
            index = 0
            while index < len(events):
                time = events[index][0]
                if (
                    time > previous_time
                    and heavy_alive > 0
                    and non_heavy_alive == 0
                ):
                    heavy_only_seconds += time - previous_time
                while (
                    index < len(events)
                    and abs(events[index][0] - time) < 1e-9
                ):
                    _, delta, is_heavy = events[index]
                    if is_heavy:
                        heavy_alive = max(0, heavy_alive + delta)
                    else:
                        non_heavy_alive = max(0, non_heavy_alive + delta)
                    index += 1
                previous_time = time

    return wave_sim_result(
        support_failures=support_failures,
        low_level_failures=low_level_failures,
        heavy_only_seconds=heavy_only_seconds,
        allocator_balance_failures=allocator_balance_failures,
        max_gap_s=max_gap_s,
        max_first_start_s=max_first_start_s,
        max_first_nonrat_s=max_first_nonrat_s,
        max_rat_only_s=max_rat_only_s,
        max_trailing_rat_only_s=max_trailing_rat_only_s,
        min_heavy_margin_s=min_heavy_margin_s,
        examples=examples,
    )


def run_checks(samples: int) -> check_report:
    """Runs all wave-template checks and returns a structured report."""
    errors: list[str] = []
    template = load_json(WAVE_TEMPLATE_PATH)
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
            f"{WAVE_TEMPLATE_PATH}: missing difficulty_templates.{DIFFICULTY_KEY}.rounds"
        )
    spawn_point_counts = load_spawn_point_counts()

    validate_frozen_and_structure(rounds, set(mobs.keys()), errors)
    validate_progression(rounds, mobs, spawn_point_counts, errors)

    wave_rows: dict[int, list[dict[str, Any]]] = {}
    max_spawn_points = max(spawn_point_counts)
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
                "heavy_margin_s": 0.0,
                "support_failures": 0,
                "low_failures": 0,
                "heavy_only_s": 0.0,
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
                        "heavy_margin_s": (
                            sim.min_heavy_margin_s
                            if sim.min_heavy_margin_s is not None
                            else 0.0
                        ),
                        "support_failures": sim.support_failures,
                        "low_failures": sim.low_level_failures,
                        "heavy_only_s": sim.heavy_only_seconds,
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
                if sim.heavy_only_seconds > 1e-6:
                    errors.append(
                        f"{prefix}: {sim.heavy_only_seconds:.2f}s of "
                        "heavy-only board time"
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
        f"spawn point counts {report.spawn_point_counts})"
    )
    header = (
        f"{'Wave':>4} {'Grps':>4} {'Entries':>7} {'Count':>9} {'Dur':>7} "
        f"{'Bounty':>8} {'Gap':>5} {'1stNR':>6} {'RatOnly':>7} {'Trail':>5} "
        f"{'HMarg':>6} {'Sup':>4} {'Low':>4} {'HOnly':>6}"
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
                f"{row['heavy_margin_s']:>6.1f} "
                f"{row['support_failures']:>4} {row['low_failures']:>4} "
                f"{row['heavy_only_s']:>6.2f}"
            )
    print("\nSup = composite support failures, Low = low-level lane "
          "concurrency failures, HOnly = heavy-only board seconds")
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
    args = parser.parse_args()
    if args.samples <= 0:
        print("error: --samples must be positive", file=sys.stderr)
        return 1
    try:
        report = run_checks(args.samples)
    except Exception as exc:  # noqa: BLE001 - report file/parse errors cleanly
        print(f"error: {exc}", file=sys.stderr)
        return 1
    print_report(report, args.samples)
    return 0 if not report.errors else 1


if __name__ == "__main__":
    raise SystemExit(main())
