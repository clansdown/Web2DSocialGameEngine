#!/usr/bin/env python3
"""
Tower Defense general wave-template progression checker.

Verifies `game/config/tower_defense/wave_templates.json` (difficulty template
"1") against the wave progression rules:

- interval floors per unit (no group may spawn faster than its floor);
- grouping rules (single-mob W1-W4, allowed mixed sets W5-6/W7+, solo
  matted_wolf/triboar/dire_wolf);
- frozen wave 1 / wave 2 canonical snapshots;
- per-unit progression W3-W13 (typical group size non-decreasing, typical
  interval non-increasing);
- strictly increasing wave duration and non-decreasing median bounty below
  the per-wave cap (1000), with W13 escalation preserved;
- sampled support coverage: every heavy spawn has proportional lower-tier
  support alive on the board, and there are no heavy-only board seconds.

Board lifetime is approximated with a reference path length of 1600 px
(compared with the 1500-4000 px routes in the Great Wolf maps) so support
coverage is required even on the shorter routes.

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

DIFFICULTY_KEY: str = "1"
WAVE_2_INDEX: int = 1
WAVE_3_INDEX: int = 2
WAVE_COUNT: int = 13
REFERENCE_PATH_PX: float = 1600.0
DEFAULT_SAMPLES: int = 2000
BOUNTY_CAP: float = 1000.0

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
    wave_rows: list[dict[str, Any]]
    strict_missing: dict[tuple[int, str, str], int]


def canonical_hash(value: Any) -> str:
    """Returns a stable SHA-256 hash of the canonical JSON encoding of value."""
    encoded = json.dumps(value, sort_keys=True, separators=(",", ":")).encode(
        "utf-8"
    )
    return hashlib.sha256(encoded).hexdigest()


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
    return True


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


def validate_progression(
    rounds: list[list[dict[str, Any]]],
    errors: list[str],
) -> None:
    """Checks per-unit group-size/interval progression and wave pacing."""
    mob_ids: list[str] = sorted(INTERVAL_FLOORS_MS.keys())
    for mob_id in mob_ids:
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
                (group["count"]["min"] + group["count"]["max"]) / 2.0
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
                    f"progression {mob_id}: typical group size drops from "
                    f"{prev_size:.1f} (W{prev_wave}) to {size:.1f} (W{wave})"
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

    # Pacing: max spawn duration strictly increases from wave 2 onward.
    durations: list[tuple[int, float]] = []
    bounties: list[tuple[int, float]] = []
    for wave_number in range(2, WAVE_COUNT + 1):
        durations.append((wave_number, wave_duration_ms(rounds[wave_number - 1])))
        bounties.append(
            (wave_number, wave_bounty_mid(rounds[wave_number - 1]))
        )
    for prev, cur in zip(durations, durations[1:]):
        if cur[1] <= prev[1] + 1e-9:
            errors.append(
                f"pacing: wave {cur[0]} duration {cur[1] / 1000:.1f}s not "
                f"longer than wave {prev[0]} ({prev[1] / 1000:.1f}s)"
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
                f"reaches/exceeds cap {BOUNTY_CAP:.0f}"
            )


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


def wave_bounty_mid(
    wave: list[dict[str, Any]],
    mobs: dict[str, Any] | None = None,
) -> float:
    """Returns the mid-range bounty (mean count times mean mob reward)."""
    if mobs is None:
        mobs = load_json(MOBS_PATH).get("mobs", {})
    total = 0.0
    for group in wave:
        if "mobs" not in group:
            continue
        mean_count = (group["count"]["min"] + group["count"]["max"]) / 2.0
        mean_reward = sum(
            mob_reward_total(mobs, mob_id) for mob_id in group["mobs"]
        ) / len(group["mobs"])
        total += mean_count * mean_reward
    return total


def wave_bounty_range(
    wave: list[dict[str, Any]],
    mobs: dict[str, Any],
) -> tuple[float, float]:
    """Returns the min/max possible bounty range for a wave."""
    low = 0.0
    high = 0.0
    for group in wave:
        if "mobs" not in group:
            continue
        rewards = [mob_reward_total(mobs, mob_id) for mob_id in group["mobs"]]
        low += group["count"]["min"] * min(rewards)
        high += group["count"]["max"] * max(rewards)
    return low, high


def load_json(path: Path) -> dict[str, Any]:
    """Loads a JSON object file."""
    with path.open("r", encoding="utf-8") as handle:
        data = json.load(handle)
    if not isinstance(data, dict):
        raise ValueError(f"{path}: expected a JSON object")
    return data


@dataclass
class group_plan:
    mobs: list[str]
    count_min: int
    count_max: int
    interval_min: int
    interval_max: int
    delay_min: int
    delay_max: int


def plan_groups(wave: list[dict[str, Any]]) -> list[group_plan]:
    """Converts a template wave into simulation plans."""
    plans: list[group_plan] = []
    for group in wave:
        if "mobs" not in group:
            continue
        plans.append(
            group_plan(
                mobs=list(group["mobs"]),
                count_min=int(group["count"]["min"]),
                count_max=int(group["count"]["max"]),
                interval_min=int(group["interval_ms"]["min"]),
                interval_max=int(group["interval_ms"]["max"]),
                delay_min=int(group["initial_delay_ms"]["min"]),
                delay_max=int(group["initial_delay_ms"]["max"]),
            )
        )
    return plans


def merged_alive_intervals(
    spawns: list[tuple[float, str]],
    lifetimes: dict[str, float],
) -> dict[str, tuple[list[float], list[float]]]:
    """Builds sorted merged alive intervals per mob id for fast lookup."""
    raw: dict[str, list[tuple[float, float]]] = {}
    for spawn_time, mob_id in spawns:
        raw.setdefault(mob_id, []).append(
            (spawn_time, spawn_time + lifetimes[mob_id])
        )
    result: dict[str, tuple[list[float], list[float]]] = {}
    for mob_id, intervals in raw.items():
        intervals.sort()
        merged: list[tuple[float, float]] = []
        for start, end in intervals:
            if merged and start <= merged[-1][1] + 1e-9:
                merged[-1] = (merged[-1][0], max(merged[-1][1], end))
            else:
                merged.append((start, end))
        result[mob_id] = (
            [interval[0] for interval in merged],
            [interval[1] for interval in merged],
        )
    return result


def is_alive_at(
    merged: dict[str, tuple[list[float], list[float]]],
    mob_id: str,
    time: float,
) -> bool:
    """Returns whether mob_id has at least one enemy alive at time."""
    entry = merged.get(mob_id)
    if entry is None:
        return False
    starts, ends = entry
    index = bisect.bisect_right(starts, time + 1e-9) - 1
    return index >= 0 and time < ends[index] - 1e-9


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


def heavy_only_seconds(
    spawns: list[tuple[float, str]],
    lifetimes: dict[str, float],
) -> float:
    """Returns total seconds where the board contains only heavy enemies."""
    if not spawns:
        return 0.0
    events: list[tuple[float, int, str]] = []
    for spawn_time, mob_id in spawns:
        events.append((spawn_time, 1, mob_id))
        events.append((spawn_time + lifetimes[mob_id], -1, mob_id))
    events.sort(key=lambda item: (item[0], item[1]))
    alive_by_mob: dict[str, int] = {}
    heavy_alive = 0
    non_heavy_alive = 0
    heavy_only_total = 0.0
    previous_time = events[0][0]
    index = 0
    total_events = len(events)
    while index < total_events:
        time = events[index][0]
        if time > previous_time and heavy_alive > 0 and non_heavy_alive == 0:
            heavy_only_total += time - previous_time
        while index < total_events and abs(events[index][0] - time) < 1e-9:
            _, delta, mob_id = events[index]
            before = alive_by_mob.get(mob_id, 0)
            after = max(0, before + delta)
            alive_by_mob[mob_id] = after
            if mob_id in HEAVY_MOBS:
                heavy_alive += after - before
            else:
                non_heavy_alive += after - before
            index += 1
        previous_time = time
    return heavy_only_total


def simulate_wave(
    wave: list[dict[str, Any]],
    mobs: dict[str, Any],
    samples: int,
    wave_number: int,
) -> tuple[dict[tuple[str, str], int], float, list[dict[str, Any]]]:
    """Samples resolved schedules and returns strict-miss counts, heavy-only
    duration, and the first composite-support failure samples."""
    plans = plan_groups(wave)
    lifetimes: dict[str, float] = {
        mob_id: REFERENCE_PATH_PX / (float(entry.get("speed", 1.0)) * 60.0)
        for mob_id, entry in mobs.items()
    }
    strict_misses: dict[tuple[str, str], int] = {}
    heavy_only_total = 0.0
    failures: list[dict[str, Any]] = []
    for seed in range(samples):
        rng = random.Random(seed * 131 + wave_number)
        spawns: list[tuple[float, str]] = []
        for plan in plans:
            mob_id = rng.choice(plan.mobs)
            count = rng.randint(plan.count_min, plan.count_max)
            interval_s = rng.randint(plan.interval_min, plan.interval_max) / 1000.0
            delay_s = rng.randint(plan.delay_min, plan.delay_max) / 1000.0
            for spawn_index in range(count):
                spawns.append((delay_s + spawn_index * interval_s, mob_id))
        spawns.sort(key=lambda item: item[0])
        merged = merged_alive_intervals(spawns, lifetimes)
        for spawn_time, mob_id in spawns:
            if mob_id not in HEAVY_MOBS:
                continue
            alive = {
                candidate
                for candidate in merged
                if is_alive_at(merged, candidate, spawn_time)
            }
            if not heavy_support_ok(mob_id, alive):
                failures.append(
                    {
                        "wave": wave_number,
                        "seed": seed,
                        "time": spawn_time,
                        "mob": mob_id,
                        "alive": sorted(alive),
                    }
                )
            # Strict per-tier info (not a failure by itself).
            for tier in (
                "dire_rat",
                "wolf",
                "great_wolf",
                "boar",
                "matted_wolf",
                "triboar",
            ):
                needed = strict_needed_tiers(mob_id)
                if tier in needed and tier not in alive:
                    key = (mob_id, tier)
                    strict_misses[key] = strict_misses.get(key, 0) + 1
        heavy_only_total += heavy_only_seconds(spawns, lifetimes)
    return strict_misses, heavy_only_total, failures


def strict_needed_tiers(mob_id: str) -> tuple[str, ...]:
    """Returns the informational strict lower-tier list for a heavy mob."""
    if mob_id == "boar":
        return ("dire_rat", "wolf", "great_wolf")
    if mob_id == "matted_wolf":
        return ("dire_rat", "boar", "great_wolf", "wolf")
    if mob_id == "triboar":
        return ("dire_rat", "matted_wolf", "boar", "great_wolf", "wolf")
    if mob_id == "dire_wolf":
        return (
            "dire_rat",
            "triboar",
            "matted_wolf",
            "boar",
            "great_wolf",
            "wolf",
        )
    return ()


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

    validate_frozen_and_structure(rounds, set(mobs.keys()), errors)
    validate_progression(rounds, errors)

    wave_rows: list[dict[str, Any]] = []
    strict_missing: dict[tuple[int, str, str], int] = {}
    for wave_number in range(1, WAVE_COUNT + 1):
        wave = rounds[wave_number - 1]
        count_lo = 0
        count_hi = 0
        for group in wave:
            if "mobs" not in group:
                continue
            count_lo += group["count"]["min"]
            count_hi += group["count"]["max"]
        bounty_low, bounty_high = wave_bounty_range(wave, mobs)
        row: dict[str, Any] = {
            "wave": wave_number,
            "groups": sum(1 for group in wave if "mobs" in group),
            "count_lo": count_lo,
            "count_hi": count_hi,
            "duration_s": wave_duration_ms(wave) / 1000.0,
            "bounty_mid": wave_bounty_mid(wave, mobs),
            "bounty_low": bounty_low,
            "bounty_high": bounty_high,
            "support_failures": 0,
            "heavy_only_s": 0.0,
        }
        if wave_number >= WAVE_3_INDEX + 1:
            strict, heavy_only, failures = simulate_wave(
                wave, mobs, samples, wave_number
            )
            for (mob_id, tier), misses in strict.items():
                strict_missing[(wave_number, mob_id, tier)] = misses
            row["support_failures"] = len(failures)
            row["heavy_only_s"] = heavy_only
            if failures:
                sample = failures[0]
                errors.append(
                    f"wave {wave_number}: {len(failures)} heavy spawns "
                    f"missing composite support (e.g. seed {sample['seed']} "
                    f"t={sample['time']:.2f}s {sample['mob']} alive="
                    f"{', '.join(sample['alive'])})"
                )
            if heavy_only > 1e-6:
                errors.append(
                    f"wave {wave_number}: {heavy_only:.2f}s of heavy-only "
                    "board time across samples"
                )
        wave_rows.append(row)
    return check_report(
        errors=errors, wave_rows=wave_rows, strict_missing=strict_missing
    )


def print_report(report: check_report, samples: int) -> None:
    """Prints the per-wave metrics and any invariant failures."""
    print(
        f"TD wave progression check "
        f"({samples} samples/wave, reference path {REFERENCE_PATH_PX:.0f}px)"
    )
    header = (
        f"{'Wave':>4} {'Groups':>6} {'Count':>9} {'Duration':>9} "
        f"{'Bounty mid':>10} {'Range':>13} {'Support*':>8} {'HeavyOnly':>9}"
    )
    print(header)
    print("-" * len(header))
    for row in report.wave_rows:
        print(
            f"{row['wave']:>4} {row['groups']:>6} "
            f"{row['count_lo']:>4}-{row['count_hi']:<4} "
            f"{row['duration_s']:>8.1f}s {row['bounty_mid']:>10.0f} "
            f"{row['bounty_low']:>6.0f}-{row['bounty_high']:<6.0f} "
            f"{row['support_failures']:>8} {row['heavy_only_s']:>8.2f}s"
        )
    print("* composite proportional-support failures over sampled schedules")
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
        help=f"samples per wave (default {DEFAULT_SAMPLES})",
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
