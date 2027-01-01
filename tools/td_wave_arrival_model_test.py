#!/usr/bin/env python3
"""Pure regression checks for the TD wave modeled-arrival helpers."""

from __future__ import annotations

import contextlib
import importlib.util
import io
import math
import sys
from pathlib import Path
from typing import Any

CHECKER_PATH = Path(__file__).resolve().parent / "td_wave_progression_check.py"
SPEC = importlib.util.spec_from_file_location("td_wave_progression_check", CHECKER_PATH)
assert SPEC is not None and SPEC.loader is not None
CHECKER = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = CHECKER
SPEC.loader.exec_module(CHECKER)


def group(
    mobs: list[str],
    count_max: int,
    interval_min_ms: int,
    interval_max_ms: int,
    start_max_ms: int,
) -> dict[str, Any]:
    return {
        "mobs": mobs,
        "count": {"min": count_max, "max": count_max},
        "interval_ms": {"min": interval_min_ms, "max": interval_max_ms},
        "initial_delay_ms": {"min": start_max_ms, "max": start_max_ms},
    }


def capture_report_output(
    report: Any,
    show_runs: bool = False,
    mode: str = "full",
    samples: int = 1,
    wave_number: int | None = None,
) -> tuple[str, str]:
    stdout = io.StringIO()
    stderr = io.StringIO()
    with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
        CHECKER.print_report(
            report,
            samples,
            show_runs=show_runs,
            mode=mode,
            wave_number=wave_number,
        )
    return stdout.getvalue(), stderr.getvalue()


def test_report_modes() -> None:
    waves = {
        wave_number: CHECKER.wave_arrival_model_for_wave(
            [group(["wolf"], 2, 1000, 1000, 1000)], wave_number
        )
        for wave_number in range(1, CHECKER.WAVE_COUNT + 1)
    }
    passing = CHECKER.check_report(
        errors=[],
        wave_rows={},
        spawn_layouts=[],
        arrival_models=waves,
    )
    summary_out, summary_err = capture_report_output(
        passing, mode="summary"
    )
    summary_wave_lines = [
        line
        for line in summary_out.splitlines()
        if line.strip() and line.strip()[0].isdigit()
    ]
    assert len(summary_wave_lines) == CHECKER.WAVE_COUNT
    assert summary_err == ""
    assert "OK: all wave template progression checks passed" in summary_out

    errors_out, errors_err = capture_report_output(
        passing, mode="errors_only"
    )
    assert errors_out == "\nOK: all wave template progression checks passed\n"
    assert errors_err == ""

    failing = CHECKER.check_report(
        errors=["boom"],
        wave_rows={},
        spawn_layouts=[],
        arrival_models=waves,
    )
    status_out, status_err = capture_report_output(passing, mode="status")
    assert status_err == ""
    assert status_out.count("  OK\n") == CHECKER.WAVE_COUNT + 1
    assert "FAIL" not in status_out

    mixed = CHECKER.check_report(
        errors=[
            "layout=a wave 4: boom",
            "layout=b wave 4: bang",
            "structure broken",
        ],
        wave_rows={},
        spawn_layouts=[],
        arrival_models=waves,
    )
    mixed_status_out, mixed_status_err = capture_report_output(
        mixed, mode="status"
    )
    assert mixed_status_err == ""
    assert "Wave  4  FAIL (2 issue(s))" in mixed_status_out
    assert "Global   FAIL (1 issue(s))" in mixed_status_out
    assert mixed_status_out.count("  OK\n") == CHECKER.WAVE_COUNT - 1

    wave_out, wave_err = capture_report_output(
        mixed, mode="wave", wave_number=4
    )
    assert wave_err == ""
    assert "Wave 4 — FAIL (2 issue(s) across 2 layouts)" in wave_out
    assert "boom" in wave_out and "bang" in wave_out
    assert "Global issues: 1 (not included)" in wave_out

    assert CHECKER.resolve_sample_count(None, "summary") == 1
    assert CHECKER.resolve_sample_count(25, "summary") == 25
    assert CHECKER.resolve_sample_count(None, "full") == CHECKER.DEFAULT_SAMPLES
    assert CHECKER.resolve_sample_count(None, "wave") == CHECKER.DEFAULT_SAMPLES

    focused = CHECKER.run_checks(1, only_wave=4)
    assert set(focused.arrival_models) == {4}
    assert all(
        [row["wave"] for row in rows] == [4]
        for rows in focused.wave_rows.values()
    )
    assert all(
        CHECKER.error_wave_number(error) in (None, 4)
        for error in focused.errors
    )
    friendly_out, friendly_err = capture_report_output(
        focused, mode="wave", wave_number=4
    )
    assert friendly_err == ""
    assert "seed=" not in friendly_out
    assert "2pt-" not in friendly_out and "3pt-" not in friendly_out
    if focused.errors:
        assert "On a " in friendly_out or "Example on a " in friendly_out

    fail_summary_out, fail_summary_err = capture_report_output(
        failing, mode="summary"
    )
    fail_errors_out, fail_errors_err = capture_report_output(
        failing, mode="errors_only"
    )
    full_out, full_err = capture_report_output(failing, mode="full")
    assert fail_errors_out == ""
    assert "boom" in fail_summary_err
    assert fail_summary_err == fail_errors_err == full_err
    assert "FAILED" in fail_errors_err
    assert "TD wave modeled-arrival summary" in fail_summary_out
    assert "TD wave modeled-arrival summary" not in full_out

    runs_out, _ = capture_report_output(
        passing, show_runs=True, mode="summary"
    )
    assert runs_out.count("--- modeled run arrivals") == 1


def main() -> int:
    fixed = CHECKER.run_arrival_model_for_group(
        group(["dire_wolf"], 9, 3000, 3000, 12000), 14
    )
    assert fixed.sigma_s == 0.0
    assert fixed.mean_last_s == 36.0
    assert fixed.two_sigma_last_s == 36.0
    assert fixed.max_last_s == 36.0

    w10_variable = CHECKER.run_arrival_model_for_group(
        group(["dire_wolf"], 9, 3000, 4000, 48000), 16
    )
    assert math.isclose(w10_variable.mean_last_s, 76.0)
    assert math.isclose(w10_variable.sigma_s, math.sqrt(8.0 / 12.0))
    assert math.isclose(w10_variable.two_sigma_last_s, 76.0 + 2.0 * math.sqrt(8.0 / 12.0))
    assert math.isclose(w10_variable.max_last_s, 80.0)

    w2_great = CHECKER.run_arrival_model_for_group(
        group(["great_wolf"], 28, 1500, 2000, 7000), 7
    )
    assert math.isclose(w2_great.mean_last_s, 54.25)
    assert math.isclose(w2_great.sigma_s, 0.75)
    assert math.isclose(w2_great.two_sigma_last_s, 55.75)

    degenerate = CHECKER.run_arrival_model_for_group(
        group(["wolf"], 1, 1000, 2000, 5000), 0
    )
    assert degenerate.interval_count == 0
    assert degenerate.sigma_s == 0.0
    assert degenerate.two_sigma_last_s == 5.0

    earlier = CHECKER.run_arrival_model_for_group(
        group(["dire_rat"], 100, 700, 800, 0), 0
    )
    later_smaller = CHECKER.run_arrival_model_for_group(
        group(["boar"], 4, 2000, 4000, 100000), 1
    )
    wave_model = CHECKER.wave_arrival_model_for_wave(
        [
            group(["dire_rat"], 100, 700, 800, 0),
            group(["boar"], 4, 2000, 4000, 100000),
        ],
        4,
    )
    assert wave_model.governing is not None
    assert wave_model.governing.group_index == 1
    assert wave_model.modeled_duration_s == later_smaller.two_sigma_last_s
    assert wave_model.latest_low_tier is not None
    assert wave_model.latest_low_tier.group_index == 0
    assert earlier.group_index == 0

    rounds: list[list[dict[str, Any]]] = []
    for wave_number in range(1, CHECKER.WAVE_COUNT + 1):
        wave: list[dict[str, Any]] = []
        if wave_number >= CHECKER.EXPECTED_FIRST_WAVE["matted_wolf"]:
            wave.append(group(["matted_wolf"], 6, 7000, 9000, 5000))
        if wave_number >= CHECKER.EXPECTED_FIRST_WAVE["triboar"]:
            wave.append(group(["triboar"], 6, 2000, 2000, 20000))
        if wave_number >= CHECKER.EXPECTED_FIRST_WAVE["dire_wolf"]:
            wave.append(group(["dire_wolf"], 2, 3000, 3000, 20000))
        rounds.append(wave)
    intro_errors: list[str] = []
    CHECKER.validate_wave_introductions(rounds, intro_errors)
    assert intro_errors == [], intro_errors
    assert not hasattr(CHECKER, "INTRO_MIN_INTERVAL_MS")
    test_report_modes()

    print("OK: modeled arrival checks passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
