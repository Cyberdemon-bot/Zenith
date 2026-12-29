from __future__ import annotations

import threading
import time
from collections import defaultdict
from collections.abc import Callable
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

from rich.syntax import Syntax
from rich.text import Text
from textual import events, on, work
from textual.app import App, ComposeResult
from textual.binding import Binding
from textual.containers import Horizontal, Vertical, VerticalScroll
from textual.timer import Timer
from textual.widgets import Footer, Header, Input, Static, TabbedContent, TabPane, Tree
from textual.widgets.tree import TreeNode

from .planner import TestRunResult, run_test_case
from .reporter import (
    STATUS_STYLES,
    TIME_UNITS,
    append_diff_rich,
    format_duration,
    format_wall_ms,
)
from .config import TestSelection
from .testcase import (
    EXPECTED_AST_MARKER,
    EXPECTED_DISASM_MARKER,
    EXPECTED_TYPES_MARKER,
    EXPECTED_VM_MARKER,
    TestCase,
    discover_test_cases,
    load_test_case,
    render_errors,
)
from .worker import (
    WorkerClient,
    build_explicit_worker,
    build_worker_modes,
)


_STATUS_GLYPH: dict[str, str] = {
    "PASS": "✓",
    "UPDATED": "↻",
    "FAIL": "✗",
    "TIMEOUT": "⏱",
    "CRASH": "!",
    "ERROR": "!",
}
_STATUS_ICON: dict[str, tuple[str, str]] = {
    status: (glyph, STATUS_STYLES[status]) for status, glyph in _STATUS_GLYPH.items()
}

_FRAC_BLOCKS = " ▏▎▍▌▋▊▉█"
_GROUP_ORDER = ("e2e", "parser", "tc", "vm", "cg", "other")
_ARTIFACT_STAGES: tuple[tuple[str, str, str, str], ...] = (
    ("art-ast", "art-ast-view", "AST", EXPECTED_AST_MARKER),
    ("art-types", "art-types-view", "Types", EXPECTED_TYPES_MARKER),
    ("art-disasm", "art-disasm-view", "Disasm", EXPECTED_DISASM_MARKER),
    ("art-vm", "art-vm-view", "VM", EXPECTED_VM_MARKER),
)


def _group_name(test_name: str) -> str:
    for prefix in ("e2e", "parser", "tc", "vm", "cg"):
        if test_name.startswith(prefix + "_") or test_name.startswith(prefix + "/"):
            return prefix
    return "other"


def _append_bar(out: Text, value: int, max_val: int, width: int, style: str) -> None:
    if value <= 0 or max_val <= 0:
        out.append("▏", style=f"dim {style}")
        out.append(" " * max(0, width - 1))
        return
    eighths = max(1, int(round((value / max_val) * width * 8)))
    full = eighths // 8
    rem = eighths % 8
    bar = "█" * full + (_FRAC_BLOCKS[rem] if rem else "")
    out.append(bar, style=style)
    if len(bar) < width:
        out.append(" " * (width - len(bar)))


def _has_all_executed_artifacts(res: TestRunResult) -> bool:
    if not res.outputs:
        return False
    executed_stages = {stage for stage, _ in res.timings_us}
    if "Parse" in executed_stages and EXPECTED_AST_MARKER not in res.outputs:
        return False
    if "Check" in executed_stages and EXPECTED_TYPES_MARKER not in res.outputs:
        return False
    if ("CodeGen" in executed_stages or "Asm" in executed_stages) and not res.errors:
        if EXPECTED_DISASM_MARKER not in res.outputs:
            return False
    if "Exec" in executed_stages and EXPECTED_VM_MARKER not in res.outputs:
        return False
    return True


def _mode_color(mode: str) -> str:
    return "yellow" if mode == "debug" else "cyan"


def _format_speedup(base_us: int, cmp_us: int) -> tuple[str, str]:
    if base_us > 0 and cmp_us > 0:
        ratio = base_us / cmp_us
        text = f"{ratio:.0f}x" if ratio >= 100.0 else f"{ratio:.1f}x"
        return text, "green" if ratio >= 1.0 else "yellow"
    return "—", "dim"


def _timing_bars(timings_us: list[tuple[str, int]], unit: str, width: int = 24) -> Text:
    out = Text()
    if not timings_us:
        out.append("(no stage timings recorded)\n", style="dim")
        return out

    max_us = max((us for _, us in timings_us), default=0)
    for name, us in timings_us:
        out.append(f"  {name:<8} ", style="bold")
        _append_bar(out, us, max_us, width, "cyan")
        out.append(f" {format_duration(us, unit)}\n", style="dim")
    return out


def _append_multi_mode_stage_table(
    out: Text,
    modes: list[str],
    bar_mode: str,
    ordered_stages: list[str],
    stage_us: dict[str, dict[str, int]],
    stage_present: dict[str, set[str]],
    unit: str,
    trailing_header: str,
    trailing_header_style: str,
    trailing_divider: str,
    append_trailing: Callable[[Text, str, int, int], None],
) -> None:
    out.append(f"  {'Stage':<8}", style="dim bold")
    for m in modes:
        m_color = _mode_color(m)
        out.append(f"  {m:>9}", style=f"bold {m_color}" if m == bar_mode else m_color)
    if len(modes) == 2:
        out.append(f"  {'ratio':>6}", style="dim bold")
    if trailing_header:
        out.append(f"  {trailing_header}", style=trailing_header_style)
    out.append("\n")

    out.append(f"  {'─' * 8}", style="dim")
    for _ in modes:
        out.append(f"  {'─' * 9}", style="dim")
    if len(modes) == 2:
        out.append(f"  {'─' * 6}", style="dim")
    if trailing_divider:
        out.append(f"  {trailing_divider}", style="dim")
    out.append("\n")

    max_bar_us = max((stage_us[bar_mode].get(s, 0) for s in ordered_stages), default=0) or 1
    for stage in ordered_stages:
        out.append(f"  {stage:<8}", style="bold")
        for m in modes:
            if stage in stage_present[m]:
                val_str = format_duration(stage_us[m][stage], unit)
                out.append(f"  {val_str:>9}", style="white" if m == bar_mode else "dim")
            else:
                out.append(f"  {'—':>9}", style="dim")
        if len(modes) == 2:
            m0, m1 = modes[0], modes[1]
            if stage in stage_present[m0] and stage in stage_present[m1]:
                r_str, r_style = _format_speedup(stage_us[m0][stage], stage_us[m1][stage])
            else:
                r_str, r_style = "—", "dim"
            out.append(f"  {r_str:>6}", style=r_style)
        append_trailing(out, stage, stage_us[bar_mode].get(stage, 0), max_bar_us)
        out.append("\n")

    out.append(f"  {'─' * 8}", style="dim")
    for _ in modes:
        out.append(f"  {'─' * 9}", style="dim")
    if len(modes) == 2:
        out.append(f"  {'─' * 6}", style="dim")
    out.append("\n")

    out.append(f"  {'Total':<8}", style="bold")
    totals = {m: sum(stage_us[m].values()) for m in modes}
    for m in modes:
        out.append(
            f"  {format_duration(totals[m], unit):>9}",
            style="bold white" if m == bar_mode else "bold dim",
        )
    if len(modes) == 2:
        r_str, r_style = _format_speedup(totals[modes[0]], totals[modes[1]])
        out.append(f"  {r_str:>6}", style=f"bold {r_style}")
    out.append("\n")


def _render_stage_timings(
    res: TestRunResult,
    unit: str,
    mode_results: dict[str, TestRunResult] | None = None,
    active_mode: str = "",
    bar_width: int = 18,
) -> Text:
    if not mode_results or len(mode_results) <= 1:
        return _timing_bars(res.timings_us, unit)

    modes = list(mode_results.keys())
    bar_mode = active_mode if active_mode in mode_results else modes[-1]
    stage_order: list[str] = []
    stage_us: dict[str, dict[str, int]] = {m: defaultdict(int) for m in modes}
    stage_seen: dict[str, set[str]] = {m: set() for m in modes}

    for m in modes:
        for stage, us in mode_results[m].timings_us:
            stage_seen[m].add(stage)
            stage_us[m][stage] += us
            if stage not in stage_order:
                stage_order.append(stage)

    out = Text()
    if not stage_order:
        out.append("(no stage timings recorded)\n", style="dim")
        return out

    bar_color = _mode_color(bar_mode)

    def _append_single_bar(buf: Text, _stage: str, bar_us: int, max_us: int) -> None:
        buf.append("  ")
        _append_bar(buf, bar_us, max_us, bar_width, bar_color)

    _append_multi_mode_stage_table(
        out=out,
        modes=modes,
        bar_mode=bar_mode,
        ordered_stages=stage_order,
        stage_us=stage_us,
        stage_present=stage_seen,
        unit=unit,
        trailing_header=bar_mode,
        trailing_header_style=f"bold {bar_color}",
        trailing_divider="─" * bar_width,
        append_trailing=_append_single_bar,
    )
    return out


def _render_status_detail(
    tc: TestCase,
    res: TestRunResult,
    unit: str,
    mode_results: dict[str, TestRunResult] | None = None,
    active_mode: str = "",
    shown_mode: str = "",
) -> Text:
    out = Text()
    icon, style = _STATUS_ICON.get(res.status, ("?", "white"))
    out.append(f"{icon} {res.status} ", style=f"bold {style}")
    out.append(tc.name, style="bold")
    out.append(f"  ({tc.kind}, C++ {format_duration(res.total_cpp_us, unit)})\n", style="dim")

    if mode_results and len(mode_results) > 1:
        out.append("  Modes: ", style="dim")
        for idx, (m, mr) in enumerate(mode_results.items()):
            if idx > 0:
                out.append("  ·  ", style="dim")
            m_icon, m_style = _STATUS_ICON.get(mr.status, ("?", "white"))
            marker = "*" if m == active_mode else ""
            out.append(f"{marker}{m}: ", style="bold white" if m == active_mode else "dim")
            out.append(f"{m_icon} {mr.status}", style=m_style)
            out.append(f" ({format_duration(mr.total_cpp_us, unit)})", style="dim")
        if shown_mode and active_mode and shown_mode != active_mode:
            out.append(f"  [showing {shown_mode} failure]", style="bold yellow")
        out.append("\n")

    out.append("\n")

    if res.status == "TIMEOUT":
        out.append("Killed while executing: ", style="bold yellow")
        out.append(f"{res.last_cmd}\n", style="yellow")
        if res.stderr:
            out.append("\nstderr:\n", style="bold red")
            out.append(res.stderr + "\n", style="red")
        out.append("\nCompleted stages before hang:\n", style="bold")
        out.append_text(
            _render_stage_timings(res, unit, mode_results=mode_results, active_mode=active_mode)
        )
        return out

    if res.status == "CRASH":
        out.append(f"Worker crashed ({res.crash_signal}) during: ", style="bold red")
        out.append(f"{res.last_cmd}\n", style="red")
        if res.stderr:
            out.append("\nstderr:\n", style="bold red")
            out.append(res.stderr + "\n", style="red")
        out.append("\nCompleted stages before crash:\n", style="bold")
        out.append_text(
            _render_stage_timings(res, unit, mode_results=mode_results, active_mode=active_mode)
        )
        return out

    if res.status == "ERROR":
        out.append("Fatal error: ", style="bold red")
        out.append(res.fatal_error + "\n", style="red")
        return out

    if res.mismatches:
        for m in res.mismatches:
            out.append(f"{m.section} mismatch:\n", style="bold red")
            append_diff_rich(out, m.expected, m.actual, m.section, context=3)
            out.append("\n")
    else:
        if res.errors:
            out.append("EXPECTED ERRORS\n", style="bold cyan")
            out.append(render_errors(res.errors) + "\n\n", style="white")
        for marker, body in res.outputs.items():
            label = marker.replace("// === ", "").replace(" ===", "")
            out.append(f"{label}\n", style="bold cyan")
            preview_lines = body.splitlines()
            if len(preview_lines) > 25:
                out.append("\n".join(preview_lines[:25]) + "\n", style="white")
                out.append(
                    f"... ({len(preview_lines) - 25} more lines — press 3 for Artifacts)\n\n",
                    style="dim",
                )
            else:
                out.append(body + "\n\n", style="white")

    out.append("Stage Timings:\n", style="bold")
    out.append_text(
        _render_stage_timings(res, unit, mode_results=mode_results, active_mode=active_mode)
    )
    return out


@dataclass
class _RunSnapshot:
    passed: int
    total: int
    cpp_us: int
    wall_ms: float
    mode: str = ""
    stage_totals: dict[str, int] = field(default_factory=dict)


def _make_snapshot(results: list[TestRunResult], wall_ms: float, mode: str = "") -> _RunSnapshot:
    passed = sum(1 for r in results if r.status in ("PASS", "UPDATED"))
    stage_totals: dict[str, int] = defaultdict(int)
    cpp_us = 0
    for r in results:
        cpp_us += r.total_cpp_us
        for stage, us in r.timings_us:
            stage_totals[stage] += us
    return _RunSnapshot(
        passed=passed,
        total=len(results),
        cpp_us=cpp_us,
        wall_ms=wall_ms,
        mode=mode,
        stage_totals=dict(stage_totals),
    )


def _percentile(sorted_vals: list[int], pct: float) -> int:
    if not sorted_vals:
        return 0
    idx = int(round((pct / 100.0) * (len(sorted_vals) - 1)))
    idx = max(0, min(len(sorted_vals) - 1, idx))
    return sorted_vals[idx]


def _append_delta(out: Text, delta_us: int, prev_us: int, unit: str, show_pct: bool = True) -> None:
    if delta_us == 0:
        out.append("  ±0", style="dim")
        return
    arrow = "▼" if delta_us < 0 else "▲"
    style = "green" if delta_us < 0 else "yellow"
    mag = format_duration(abs(delta_us), unit)
    if show_pct and prev_us > 0:
        pct = (delta_us / prev_us) * 100.0
        out.append(f"  {arrow}{mag} ({pct:+.1f}%)", style=style)
    else:
        out.append(f"  {arrow}{mag}", style=style)


def _append_modes_overview(
    out: Text,
    active_mode: str,
    unit: str,
    all_mode_results: dict[str, list[TestRunResult]],
    all_mode_wall_ms: dict[str, float] | None,
) -> None:
    out.append("All Modes Overview\n", style="bold underline")
    for m, m_results in all_mode_results.items():
        m_total = len(m_results)
        m_passed = sum(1 for r in m_results if r.status in ("PASS", "UPDATED"))
        m_cpp_us = sum(r.total_cpp_us for r in m_results)
        m_wall = (all_mode_wall_ms or {}).get(m, 0.0)
        m_ok = m_passed == m_total
        prefix = "▶ " if m == active_mode else "  "
        out.append(f"  {prefix}{m:<8} ", style="bold cyan" if m == active_mode else "bold")
        out.append(f"{m_passed}/{m_total} passed  ", style="bold green" if m_ok else "bold red")
        out.append(
            f"C++ {format_duration(m_cpp_us, unit)}  (wall {format_wall_ms(m_wall, unit)})\n",
            style="dim",
        )
    if "debug" in all_mode_results and "release" in all_mode_results:
        dbg_us = sum(r.total_cpp_us for r in all_mode_results["debug"])
        rel_us = sum(r.total_cpp_us for r in all_mode_results["release"])
        if dbg_us > 0 and rel_us > 0:
            out.append(
                f"  Speedup:   release is {dbg_us / rel_us:.2f}x faster than debug (C++ time)\n",
                style="cyan",
            )
    out.append("  Press 'm' to switch detailed breakdown between modes.\n\n", style="dim")


def _append_suite_totals(
    out: Text,
    results: list[TestRunResult],
    wall_ms: float,
    unit: str,
    mode: str,
    prev: _RunSnapshot | None,
) -> int:
    total = len(results)
    passed = sum(1 for r in results if r.status in ("PASS", "UPDATED"))
    failed = sum(1 for r in results if r.status == "FAIL")
    timeouts = sum(1 for r in results if r.status == "TIMEOUT")
    crashes = sum(1 for r in results if r.status == "CRASH")
    errors = sum(1 for r in results if r.status == "ERROR")
    total_cpp_us = sum(r.total_cpp_us for r in results)

    all_ok = (failed + timeouts + crashes + errors) == 0
    title = f"Suite Summary [{mode}]" if mode else "Suite Summary"
    out.append(title + "\n", style="bold underline")
    out.append(f"  Passed:   {passed}/{total}", style="bold green" if all_ok else "green")
    if prev is not None and passed != prev.passed:
        diff_p = passed - prev.passed
        out.append(f"  ({diff_p:+d})", style="bold green" if diff_p > 0 else "bold red")
    out.append("\n")
    if failed:
        out.append(f"  Failed:   {failed}\n", style="bold red")
    if timeouts:
        out.append(f"  Timeout:  {timeouts}\n", style="bold yellow")
    if crashes:
        out.append(f"  Crash:    {crashes}\n", style="bold red")
    if errors:
        out.append(f"  Error:    {errors}\n", style="bold red")

    out.append(f"  C++ Time: {format_duration(total_cpp_us, unit)}", style="dim")
    if prev is not None:
        _append_delta(out, total_cpp_us - prev.cpp_us, prev.cpp_us, unit, show_pct=True)
    out.append(f"  (wall: {format_wall_ms(wall_ms, unit)})\n\n", style="dim")
    return total_cpp_us


def _append_latency_line(out: Text, results: list[TestRunResult], total_cpp_us: int, unit: str) -> None:
    if not results:
        return
    sorted_us = sorted(r.total_cpp_us for r in results)
    avg_us = int(round(total_cpp_us / len(results)))
    out.append("Latency (per test, C++):\n", style="bold")
    out.append(
        f"  min {format_duration(sorted_us[0], unit)}  ·  "
        f"p50 {format_duration(_percentile(sorted_us, 50), unit)}  ·  "
        f"p90 {format_duration(_percentile(sorted_us, 90), unit)}  ·  "
        f"p99 {format_duration(_percentile(sorted_us, 99), unit)}  ·  "
        f"max {format_duration(sorted_us[-1], unit)}  "
        f"(avg {format_duration(avg_us, unit)})\n\n",
        style="dim",
    )


def _append_summary_stage_table(
    out: Text,
    results: list[TestRunResult],
    unit: str,
    mode: str,
    prev: _RunSnapshot | None,
    all_mode_results: dict[str, list[TestRunResult]] | None,
) -> None:
    if all_mode_results and len(all_mode_results) > 1:
        modes = list(all_mode_results.keys())
        bar_mode = mode if mode in all_mode_results else modes[-1]
        stage_totals_by_mode: dict[str, dict[str, int]] = {m: defaultdict(int) for m in modes}
        stage_counts_by_mode: dict[str, dict[str, int]] = {m: defaultdict(int) for m in modes}
        all_stages: set[str] = set()
        for m in modes:
            for r in all_mode_results[m]:
                for stage, us in r.timings_us:
                    stage_totals_by_mode[m][stage] += us
                    stage_counts_by_mode[m][stage] += 1
                    all_stages.add(stage)

        if not all_stages:
            return

        ordered_stages = sorted(
            all_stages,
            key=lambda s: (
                stage_totals_by_mode[bar_mode].get(s, 0),
                sum(stage_totals_by_mode[m].get(s, 0) for m in modes),
            ),
            reverse=True,
        )
        stage_present = {
            m: {s for s, cnt in stage_counts_by_mode[m].items() if cnt > 0} for m in modes
        }
        sum_bar_us = sum(stage_totals_by_mode[bar_mode].values()) or 1
        bar_color = _mode_color(bar_mode)
        bar_w = 12
        share_hdr = f"share ({bar_mode})"

        out.append("Time by Stage:\n", style="bold")

        def _append_share_and_avg(buf: Text, stage: str, bar_us: int, max_us: int) -> None:
            cnt = stage_counts_by_mode[bar_mode].get(stage, 0)
            pct = (bar_us / sum_bar_us) * 100.0
            avg_stage_us = int(round(bar_us / cnt)) if cnt else 0
            buf.append("  ")
            _append_bar(buf, bar_us, max_us, bar_w, bar_color)
            buf.append(
                f" {pct:4.1f}%  avg {format_duration(avg_stage_us, unit):>6} ({cnt}x)",
                style="dim",
            )
            if prev is not None and stage in prev.stage_totals:
                delta = bar_us - prev.stage_totals[stage]
                if delta != 0:
                    _append_delta(buf, delta, prev.stage_totals[stage], unit, show_pct=False)

        _append_multi_mode_stage_table(
            out=out,
            modes=modes,
            bar_mode=bar_mode,
            ordered_stages=ordered_stages,
            stage_us=stage_totals_by_mode,
            stage_present=stage_present,
            unit=unit,
            trailing_header=f"{share_hdr:<18}  avg ({bar_mode})",
            trailing_header_style="dim bold",
            trailing_divider=f"{'─' * 18}  {'─' * 16}",
            append_trailing=_append_share_and_avg,
        )
        out.append("\n")
        return

    stage_totals: dict[str, int] = defaultdict(int)
    stage_counts: dict[str, int] = defaultdict(int)
    for r in results:
        for stage, us in r.timings_us:
            stage_totals[stage] += us
            stage_counts[stage] += 1
    if not stage_totals:
        return

    out.append("Time by Stage:\n", style="bold")
    ordered_stages = sorted(stage_totals.items(), key=lambda item: item[1], reverse=True)
    sum_stage_us = sum(stage_totals.values()) or 1
    max_stage_us = ordered_stages[0][1] or 1
    bar_w = 24
    for stage, us in ordered_stages:
        cnt = stage_counts[stage]
        pct = (us / sum_stage_us) * 100.0
        avg_stage_us = int(round(us / cnt)) if cnt else 0
        out.append(f"  {stage:<8} ", style="bold")
        _append_bar(out, us, max_stage_us, bar_w, "cyan")
        out.append(
            f" {format_duration(us, unit):>7}  {pct:4.1f}%  avg {format_duration(avg_stage_us, unit)} ({cnt}x)",
            style="dim",
        )
        if prev is not None and stage in prev.stage_totals:
            delta = us - prev.stage_totals[stage]
            if delta != 0:
                _append_delta(out, delta, prev.stage_totals[stage], unit, show_pct=False)
        out.append("\n")
    out.append("\n")


def _append_slowest_tests(out: Text, results: list[TestRunResult], unit: str) -> None:
    if not results:
        return
    out.append("Top 10 Slowest Tests (C++ time):\n", style="bold")
    top10 = sorted(results, key=lambda r: r.total_cpp_us, reverse=True)[:10]
    max_us = top10[0].total_cpp_us or 1
    name_w = max(24, *(len(r.name) for r in top10))
    for r in top10:
        out.append(f"  {r.name:<{name_w}} ", style="white")
        _append_bar(out, r.total_cpp_us, max_us, 20, "magenta")
        out.append(f" {format_duration(r.total_cpp_us, unit)}\n", style="dim")


def _render_summary(
    results: list[TestRunResult],
    wall_ms: float,
    unit: str,
    mode: str = "",
    prev: _RunSnapshot | None = None,
    all_mode_results: dict[str, list[TestRunResult]] | None = None,
    all_mode_wall_ms: dict[str, float] | None = None,
) -> Text:
    out = Text()
    if all_mode_results and len(all_mode_results) > 1:
        _append_modes_overview(out, mode, unit, all_mode_results, all_mode_wall_ms)
    total_cpp_us = _append_suite_totals(out, results, wall_ms, unit, mode, prev)
    _append_latency_line(out, results, total_cpp_us, unit)
    _append_summary_stage_table(out, results, unit, mode, prev, all_mode_results)
    _append_slowest_tests(out, results, unit)
    return out


class PaneSplitter(Static):
    """Draggable vertical divider between the explorer and detail panes."""

    def __init__(self, *args: Any, **kwargs: Any) -> None:
        super().__init__("", *args, **kwargs)
        self._dragging = False
        self._last_drag_ts = 0.0

    def on_mouse_down(self, event: events.MouseDown) -> None:
        if event.button == 1:
            self._dragging = True
            self._last_drag_ts = 0.0
            self.capture_mouse()
            self.add_class("dragging")

    def on_mouse_move(self, event: events.MouseMove) -> None:
        if not self._dragging:
            return
        now = time.monotonic()
        if now - self._last_drag_ts < 0.025:
            return
        self._last_drag_ts = now
        total_w = self.app.size.width
        if total_w <= 0:
            return
        pct = int(round((event.screen_x / total_w) * 50)) * 2  # snap to 2% steps
        if isinstance(self.app, ZenithTestExplorer):
            self.app.set_split_pct(pct)

    def on_mouse_up(self, event: events.MouseUp) -> None:
        if self._dragging:
            self._dragging = False
            self.release_mouse()
            self.remove_class("dragging")


class ZenithTestExplorer(App[int]):
    TITLE = "Zenith Test Explorer"
    CSS = """
    #main-split {
        height: 1fr;
    }
    #left-pane {
        width: 34%;
        min-width: 22;
    }
    #filter-input {
        dock: top;
        margin: 0;
    }
    #selected-bar {
        dock: top;
        height: 1;
        padding: 0 1;
        background: $surface-lighten-1;
        color: $text-muted;
        text-overflow: ellipsis;
    }
    #test-tree {
        height: 1fr;
    }
    #splitter {
        width: 1;
        height: 1fr;
        background: $primary-darken-2;
    }
    #splitter:hover, #splitter.dragging {
        background: $accent;
    }
    #right-pane {
        width: 1fr;
        padding: 0 1;
    }
    #artifact-tabs {
        height: 1fr;
    }
    .detail-scroll {
        height: 1fr;
        padding: 1 1;
    }
    """

    BINDINGS = [
        Binding("q", "quit", "Quit"),
        Binding("j", "cursor_down", "Down", show=False),
        Binding("k", "cursor_up", "Up", show=False),
        Binding("/", "focus_filter", "Filter"),
        Binding("escape", "blur_filter", "Back", show=False),
        Binding("[", "shrink_left", "Wider Right", show=False),
        Binding("]", "widen_left", "Wider Left", show=False),
        Binding("t", "cycle_unit", "Unit"),
        Binding("m", "toggle_mode", "Mode"),
        Binding("r", "rerun_selected", "Re-run"),
        Binding("R", "rerun_all", "Run All"),
        Binding("b", "rebuild_and_run", "Build+Run"),
        Binding("u", "update_selected", "Update"),
        Binding("f", "toggle_failures_only", "Fails Only"),
        Binding("1", "tab_1", "Status", show=False),
        Binding("2", "tab_2", "Source", show=False),
        Binding("3", "tab_3", "Artifacts", show=False),
        Binding("4", "tab_4", "Summary", show=False),
    ]

    def __init__(
        self,
        cases_dir: Path,
        project_root: Path,
        targets: list[tuple[str, Path]],
        timeout_ms: int = 2000,
        unit: str = "auto",
        explicit_worker: str | None = None,
        selection: TestSelection | None = None,
        config_label: str | None = None,
        skipped_count: int = 0,
    ) -> None:
        super().__init__()
        if not targets:
            raise ValueError("At least one TestWorker target is required.")
        self.cases_dir = cases_dir
        self.project_root = project_root
        self.modes: list[str] = [m for m, _ in targets]
        self._explicit_worker = explicit_worker
        self.selection = selection if selection is not None else TestSelection()
        self.config_label = config_label
        self.skipped_count = skipped_count
        self.view_mode: str = "release" if "release" in self.modes else self.modes[0]
        self.timeout_ms = timeout_ms
        self.unit = unit

        self._worker_lock = threading.Lock()
        self._closing: bool = False
        self.workers_by_mode: dict[str, WorkerClient] = {}
        try:
            for m, p in targets:
                self.workers_by_mode[m] = WorkerClient(p, cwd=project_root)
        except Exception:
            for w in self.workers_by_mode.values():
                w.close()
            raise
        self.cases: list[TestCase] = []
        self.case_map: dict[str, TestCase] = {}
        self.mode_results: dict[str, dict[str, TestRunResult]] = {m: {} for m in self.modes}
        self.mode_wall_ms: dict[str, float] = {m: 0.0 for m in self.modes}
        self.results: dict[str, TestRunResult] = {}
        self._prev_snapshots: dict[str, _RunSnapshot] = {}
        self.failures_only: bool = False
        self.selected_name: str | None = None
        self.left_pct: int = 34
        self._busy: bool = False

        # Render caches (eliminates redundant Pygments/difflib/Text work on j/k navigation)
        self._status_cache: dict[tuple[str, str, str], Text] = {}
        self._source_cache: dict[str, Syntax] = {}
        self._artifact_cache: dict[tuple[str, str], dict[str, str]] = {}
        self._leaf_nodes: dict[str, TreeNode[str | None]] = {}
        self._group_nodes: dict[str, TreeNode[str | None]] = {}
        self._filter_timer: Timer | None = None
        self._rendered_source_for: str | None = None
        self._rendered_artifacts_for: tuple[str, str] | None = None

    def compose(self) -> ComposeResult:
        yield Header(show_clock=False)
        with Horizontal(id="main-split"):
            with Vertical(id="left-pane"):
                yield Input(placeholder="/ Filter tests...", id="filter-input")
                yield Static("Selected: (none)", id="selected-bar")
                yield Tree[str | None]("Tests", id="test-tree")
            yield PaneSplitter(id="splitter")
            with Vertical(id="right-pane"):
                with TabbedContent(id="detail-tabs"):
                    with TabPane("1: Status / Diff", id="tab-status"):
                        with VerticalScroll(classes="detail-scroll"):
                            yield Static("Running test suite...", id="status-view")
                    with TabPane("2: Source", id="tab-source"):
                        with VerticalScroll(classes="detail-scroll"):
                            yield Static("No test selected.", id="source-view")
                    with TabPane("3: Artifacts", id="tab-artifacts"):
                        with TabbedContent(id="artifact-tabs"):
                            for pane_id, view_id, stage_label, _ in _ARTIFACT_STAGES:
                                with TabPane(stage_label, id=pane_id):
                                    with VerticalScroll(classes="detail-scroll"):
                                        yield Static("No test selected.", id=view_id)
                    with TabPane("4: Summary", id="tab-summary"):
                        with VerticalScroll(classes="detail-scroll"):
                            yield Static("", id="summary-view")
        yield Footer()

    def on_mount(self) -> None:
        tree = self.query_one("#test-tree", Tree)
        tree.show_root = False
        tree.focus()
        self._start_run_all(rebuild=False)

    def _close_workers(self) -> None:
        with self._worker_lock:
            self._closing = True
            for worker in self.workers_by_mode.values():
                worker.close()

    def on_unmount(self) -> None:
        self.workers.cancel_all()
        self._close_workers()

    def _call_ui(self, fn: Callable[..., Any], *args: Any) -> None:
        try:
            self.call_from_thread(fn, *args)
        except RuntimeError:
            pass

    def _finish_busy(self) -> None:
        self._busy = False

    def _start_run_all(self, rebuild: bool = False) -> None:
        if self._busy:
            return
        self._busy = True
        self.run_all_tests(rebuild=rebuild)

    def _start_run_single(self, name: str, update: bool = False) -> None:
        if self._busy:
            return
        tc_old = self.case_map.get(name)
        if tc_old is None:
            return
        self._busy = True
        self._run_single(name, tc_old.path, update=update)

    def set_split_pct(self, pct: int) -> None:
        clamped = max(18, min(72, pct))
        if clamped == self.left_pct:
            return
        self.left_pct = clamped
        self.query_one("#left-pane", Vertical).styles.width = f"{clamped}%"

    @work(thread=True, exclusive=True, group="runner")
    def run_all_tests(self, rebuild: bool = False) -> None:
        new_bins: dict[str, Path] = {}
        try:
            if self._closing:
                return
            if rebuild:
                build_desc = " + ".join(self.modes)
                self._call_ui(self._set_subtitle, f"Building TestWorker ({build_desc})...")
                try:
                    if self._explicit_worker is not None:
                        new_bin = build_explicit_worker(
                            self._explicit_worker,
                            project_root=self.project_root,
                            capture_output=True,
                        )
                        new_bins[self.modes[0]] = new_bin
                    else:
                        new_bins = build_worker_modes(
                            self.modes,
                            project_root=self.project_root,
                            capture_output=True,
                        )
                except Exception as exc:
                    if not self._closing:
                        self._call_ui(self._show_build_error, str(exc))
                    return
                with self._worker_lock:
                    if self._closing:
                        return
                    for m, bin_path in new_bins.items():
                        self.workers_by_mode[m].restart(binary_path=bin_path)

            cases = discover_test_cases(self.cases_dir, selection=self.selection)
            new_mode_results: dict[str, dict[str, TestRunResult]] = {}
            new_mode_wall_ms: dict[str, float] = {}
            for m in self.modes:
                if self._closing:
                    return
                self._call_ui(self._set_subtitle, f"Running tests ({m})...")
                worker = self.workers_by_mode[m]
                mode_res: dict[str, TestRunResult] = {}
                t0 = time.perf_counter()
                with self._worker_lock:
                    for tc in cases:
                        if self._closing:
                            return
                        mode_res[tc.name] = run_test_case(worker, tc, timeout_ms=self.timeout_ms)
                new_mode_wall_ms[m] = (time.perf_counter() - t0) * 1000.0
                new_mode_results[m] = mode_res

            if self._closing:
                return
            self._call_ui(
                self._apply_all_results,
                cases,
                new_mode_results,
                new_mode_wall_ms,
            )
        finally:
            self._call_ui(self._finish_busy)

    def _set_subtitle(self, text: str) -> None:
        self.sub_title = text

    def _show_build_error(self, err_text: str) -> None:
        self.sub_title = "Build failed"
        self.query_one("#status-view", Static).update(
            Text(f"xmake build TestWorker failed:\n\n{err_text}", style="bold red")
        )

    def _update_selected_bar(self, tc: TestCase | None) -> None:
        bar = self.query_one("#selected-bar", Static)
        if tc is None:
            bar.update(Text("Selected: (none)", style="dim"))
            return
        try:
            rel_path = tc.path.relative_to(self.cases_dir).as_posix()
        except ValueError:
            rel_path = tc.path.name
        label = Text()
        label.append("File: ", style="bold cyan")
        label.append(rel_path, style="white")
        bar.update(label)

    def _show_empty_selection(self) -> None:
        self.selected_name = None
        self._rendered_source_for = None
        self._rendered_artifacts_for = None
        self._update_selected_bar(None)
        hint = Text()
        hint.append("No test selected.\n\n", style="bold")
        hint.append("• Use ", style="dim")
        hint.append("j / k", style="bold")
        hint.append(" or ", style="dim")
        hint.append("↑ / ↓", style="bold")
        hint.append(" to browse tests in the explorer.\n", style="dim")
        hint.append("• Press ", style="dim")
        hint.append("m", style="bold")
        hint.append(" to switch viewed mode (debug / release).\n", style="dim")
        hint.append("• Press ", style="dim")
        hint.append("r / R / b", style="bold")
        hint.append(" to re-run test, run all, or build & run.\n", style="dim")
        hint.append("• Press ", style="dim")
        hint.append("f", style="bold")
        hint.append(" to filter failures only.\n", style="dim")
        hint.append("• Press ", style="dim")
        hint.append("t", style="bold")
        hint.append(" to switch time unit (auto / µs / ms).\n", style="dim")
        hint.append("• Press ", style="dim")
        hint.append("[ / ]", style="bold")
        hint.append(" or drag the vertical divider to resize panes.\n", style="dim")
        hint.append("• Press ", style="dim")
        hint.append("4", style="bold")
        hint.append(" to view the suite Summary.\n", style="dim")
        self.query_one("#status-view", Static).update(hint)
        empty_msg = Text("No test selected.", style="dim")
        self.query_one("#source-view", Static).update(empty_msg)
        for _, view_id, _, _ in _ARTIFACT_STAGES:
            self.query_one(f"#{view_id}", Static).update(empty_msg)

    def _select_display_result(self, name: str) -> tuple[str, TestRunResult] | None:
        view_res = self.mode_results.get(self.view_mode, {}).get(name)
        if view_res is not None and view_res.status not in ("PASS", "UPDATED"):
            return self.view_mode, view_res
        for m in self.modes:
            res = self.mode_results.get(m, {}).get(name)
            if res is not None and res.status not in ("PASS", "UPDATED"):
                return m, res
        if view_res is not None and view_res.status == "UPDATED":
            return self.view_mode, view_res
        for m in self.modes:
            res = self.mode_results.get(m, {}).get(name)
            if res is not None and res.status == "UPDATED":
                return m, res
        if view_res is not None:
            return self.view_mode, view_res
        for m in self.modes:
            res = self.mode_results.get(m, {}).get(name)
            if res is not None:
                return m, res
        return None

    def _recompute_combined_results(self) -> None:
        combined: dict[str, TestRunResult] = {}
        for tc in self.cases:
            picked = self._select_display_result(tc.name)
            if picked is not None:
                combined[tc.name] = picked[1]
        self.results = combined

    def _apply_all_results(
        self,
        cases: list[TestCase],
        new_mode_results: dict[str, dict[str, TestRunResult]],
        new_mode_wall_ms: dict[str, float],
    ) -> None:
        self._busy = False
        for m in self.modes:
            prev_map = self.mode_results.get(m)
            if prev_map:
                prev_list = [prev_map[tc.name] for tc in self.cases if tc.name in prev_map]
                self._prev_snapshots[m] = _make_snapshot(
                    prev_list, self.mode_wall_ms.get(m, 0.0), mode=m
                )
        self.cases = cases
        self.case_map = {tc.name: tc for tc in cases}
        self.mode_results = new_mode_results
        self.mode_wall_ms = new_mode_wall_ms
        self._recompute_combined_results()
        self._status_cache.clear()
        self._source_cache.clear()
        self._artifact_cache.clear()
        self._rendered_source_for = None
        self._rendered_artifacts_for = None
        self._update_header_subtitle()
        self._rebuild_tree()
        self._update_summary_tab()
        if self.selected_name and self.selected_name in self.case_map:
            self._show_test(self.selected_name)
        else:
            self._show_empty_selection()

    def _update_header_subtitle(self) -> None:
        flags: list[str] = [
            f"view:{self.view_mode}" if len(self.modes) > 1 else f"mode:{self.view_mode}",
            f"unit:{self.unit}",
        ]
        if self.config_label:
            flags.append(f"config:{Path(self.config_label).name}")
        if self.skipped_count:
            flags.append(f"skipped:{self.skipped_count}")
        if self.failures_only:
            flags.append("FAILS ONLY")

        if len(self.modes) > 1:
            mode_parts: list[str] = []
            for m in self.modes:
                res_list = list(self.mode_results.get(m, {}).values())
                total = len(res_list)
                passed = sum(1 for r in res_list if r.status in ("PASS", "UPDATED"))
                cpp_us = sum(r.total_cpp_us for r in res_list)
                mode_parts.append(f"{m} {passed}/{total} ({format_duration(cpp_us, self.unit)})")
            self.sub_title = f"{' · '.join(mode_parts)} [{' · '.join(flags)}]"
            return

        res_list = list(self.mode_results.get(self.view_mode, {}).values())
        total = len(res_list)
        passed = sum(1 for r in res_list if r.status in ("PASS", "UPDATED"))
        cpp_us = sum(r.total_cpp_us for r in res_list)
        wall_ms = self.mode_wall_ms.get(self.view_mode, 0.0)
        self.sub_title = (
            f"{passed}/{total} passed | "
            f"C++ {format_duration(cpp_us, self.unit)} "
            f"(wall {format_wall_ms(wall_ms, self.unit)}) "
            f"[{' · '.join(flags)}]"
        )

    def _make_leaf_label(self, name: str) -> Text:
        picked = self._select_display_result(name)
        shown_mode = picked[0] if picked else self.view_mode
        res = picked[1] if picked else None
        status = res.status if res else "PASS"
        icon, style = _STATUS_ICON.get(status, ("?", "white"))
        leaf_label = Text()
        leaf_label.append(f"{icon} ", style=style)
        leaf_label.append(name, style="white" if status in ("PASS", "UPDATED") else style)
        if len(self.modes) > 1 and status not in ("PASS", "UPDATED") and shown_mode != self.view_mode:
            leaf_label.append(f" [{shown_mode}]", style=style)
        view_res = self.mode_results.get(self.view_mode, {}).get(name) or res
        if view_res is not None:
            leaf_label.append(f" {format_duration(view_res.total_cpp_us, self.unit)}", style="dim")
        return leaf_label

    def _make_group_label(self, grp: str, items: list[TestCase]) -> tuple[Text, bool]:
        grp_pass = sum(
            1
            for tc in items
            if (r := self.results.get(tc.name)) is not None and r.status in ("PASS", "UPDATED")
        )
        grp_has_fail = grp_pass < len(items)
        grp_label = Text()
        grp_label.append(f"{grp} ", style="bold")
        grp_label.append(
            f"({grp_pass}/{len(items)})",
            style="bold red" if grp_has_fail else "green",
        )
        return grp_label, grp_has_fail

    def _rebuild_tree(self) -> None:
        tree = self.query_one("#test-tree", Tree)
        query = self.query_one("#filter-input", Input).value.strip().lower()
        tree.clear()
        self._leaf_nodes.clear()
        self._group_nodes.clear()

        grouped: dict[str, list[TestCase]] = defaultdict(list)
        for tc in self.cases:
            res = self.results.get(tc.name)
            if self.failures_only and res and res.status in ("PASS", "UPDATED"):
                continue
            if query and query not in tc.name.lower():
                continue
            grouped[_group_name(tc.name)].append(tc)

        for grp in _GROUP_ORDER:
            items = grouped.get(grp)
            if not items:
                continue
            grp_label, grp_has_fail = self._make_group_label(grp, items)
            branch: TreeNode[str | None] = tree.root.add(
                grp_label,
                data=None,
                expand=(grp_has_fail or bool(query) or self.failures_only),
            )
            self._group_nodes[grp] = branch
            for tc in items:
                leaf = branch.add_leaf(self._make_leaf_label(tc.name), data=tc.name)
                self._leaf_nodes[tc.name] = leaf

    def _refresh_tree_labels_in_place(self) -> None:
        for name, node in self._leaf_nodes.items():
            node.set_label(self._make_leaf_label(name))

    def _update_summary_tab(self) -> None:
        view_map = self.mode_results.get(self.view_mode, {})
        res_list = [view_map[tc.name] for tc in self.cases if tc.name in view_map]
        all_mode_lists = {
            m: [self.mode_results[m][tc.name] for tc in self.cases if tc.name in self.mode_results.get(m, {})]
            for m in self.modes
        }
        self.query_one("#summary-view", Static).update(
            _render_summary(
                res_list,
                self.mode_wall_ms.get(self.view_mode, 0.0),
                self.unit,
                mode=self.view_mode,
                prev=self._prev_snapshots.get(self.view_mode),
                all_mode_results=all_mode_lists,
                all_mode_wall_ms=self.mode_wall_ms,
            )
        )

    def _render_active_tab_for(self, name: str) -> None:
        tc = self.case_map.get(name)
        picked = self._select_display_result(name)
        if tc is None or picked is None:
            return
        shown_mode, res = picked

        active_tab = self.query_one("#detail-tabs", TabbedContent).active

        if active_tab == "tab-status":
            key = (name, self.view_mode, self.unit)
            cached = self._status_cache.get(key)
            if cached is None:
                per_mode = {
                    m: self.mode_results[m][name]
                    for m in self.modes
                    if name in self.mode_results.get(m, {})
                }
                cached = _render_status_detail(
                    tc,
                    res,
                    self.unit,
                    mode_results=per_mode,
                    active_mode=self.view_mode,
                    shown_mode=shown_mode,
                )
                self._status_cache[key] = cached
            self.query_one("#status-view", Static).update(cached)

        elif active_tab == "tab-source":
            if self._rendered_source_for == name:
                return
            syntax = self._source_cache.get(name)
            if syntax is None:
                lexer = "nasm" if tc.kind == "asm" else "rust"
                syntax = Syntax(
                    tc.input_source,
                    lexer,
                    line_numbers=True,
                    word_wrap=False,
                    theme="monokai",
                )
                self._source_cache[name] = syntax
            self.query_one("#source-view", Static).update(syntax)
            self._rendered_source_for = name

        elif active_tab == "tab-artifacts":
            mode = self.view_mode
            art_key = (name, mode)
            if self._rendered_artifacts_for == art_key:
                return
            cached = self._artifact_cache.get(art_key)
            if cached is not None:
                self._apply_artifacts(name, mode, cached)
                return
            mode_res = self.mode_results.get(mode, {}).get(name, res)
            if _has_all_executed_artifacts(mode_res):
                outputs = dict(mode_res.outputs)
                self._artifact_cache[art_key] = outputs
                self._apply_artifacts(name, mode, outputs)
                return
            self._set_artifacts_loading(name)
            self._load_artifacts_for(name, tc, mode)

    def _show_test(self, name: str) -> None:
        tc = self.case_map.get(name)
        if tc is None or name not in self.results:
            return
        self.selected_name = name
        self._update_selected_bar(tc)
        self._render_active_tab_for(name)

    def _set_artifacts_loading(self, name: str) -> None:
        if self.selected_name != name:
            return
        msg = Text(f"Inspecting {name}...", style="dim")
        for _, view_id, _, _ in _ARTIFACT_STAGES:
            self.query_one(f"#{view_id}", Static).update(msg)

    def _apply_artifacts(self, name: str, mode: str, outputs: dict[str, str]) -> None:
        if self.selected_name != name or self.view_mode != mode:
            return
        populated_panes: list[str] = []
        for pane_id, view_id, stage_label, marker in _ARTIFACT_STAGES:
            body = outputs.get(marker)
            out = Text()
            if body is not None:
                populated_panes.append(pane_id)
                line_count = len(body.splitlines()) if body else 0
                out.append(f"{stage_label} · {line_count} lines\n\n", style="dim")
                out.append(body, style="white")
            else:
                out.append(f"({stage_label} stage was not executed for this test)", style="dim")
            self.query_one(f"#{view_id}", Static).update(out)

        art_tabs = self.query_one("#artifact-tabs", TabbedContent)
        if populated_panes and art_tabs.active not in populated_panes:
            art_tabs.active = populated_panes[0]
        self._rendered_artifacts_for = (name, mode)

    @work(thread=True, exclusive=True, group="artifacts")
    def _load_artifacts_for(self, name: str, tc: TestCase, mode: str) -> None:
        if self._closing or self.selected_name != name or self.view_mode != mode or self._busy:
            return
        worker = self.workers_by_mode[mode]
        with self._worker_lock:
            if self._closing or self.selected_name != name or self.view_mode != mode or self._busy:
                return
            res = run_test_case(worker, tc, timeout_ms=self.timeout_ms, dump=True)
        outputs = dict(res.outputs)
        cacheable = res.status not in ("ERROR", "CRASH", "TIMEOUT")
        if not self._closing:
            self._call_ui(self._finish_artifacts, name, mode, outputs, cacheable)

    def _finish_artifacts(
        self,
        name: str,
        mode: str,
        outputs: dict[str, str],
        cacheable: bool,
    ) -> None:
        if cacheable:
            self._artifact_cache[(name, mode)] = outputs
        self._apply_artifacts(name, mode, outputs)

    @work(thread=True, exclusive=True, group="runner")
    def _run_single(self, name: str, path: Path, update: bool = False) -> None:
        try:
            tc = load_test_case(path, self.cases_dir)
            per_mode: dict[str, TestRunResult] = {}
            for idx, m in enumerate(self.modes):
                worker = self.workers_by_mode[m]
                with self._worker_lock:
                    if self._closing:
                        return
                    per_mode[m] = run_test_case(
                        worker,
                        tc,
                        timeout_ms=self.timeout_ms,
                        update=(update and idx == 0),
                    )
                if idx == 0 and update:
                    tc = load_test_case(path, self.cases_dir)
            if not self._closing:
                self._call_ui(self._after_single_run, name, tc, per_mode)
        finally:
            self._call_ui(self._finish_busy)

    def _after_single_run(
        self,
        name: str,
        tc: TestCase,
        per_mode: dict[str, TestRunResult],
    ) -> None:
        self._busy = False
        self.case_map[name] = tc
        self.cases = [tc if c.name == name else c for c in self.cases]
        for m, res in per_mode.items():
            self.mode_results.setdefault(m, {})[name] = res
            self._artifact_cache.pop((name, m), None)
            for u in TIME_UNITS:
                self._status_cache.pop((name, m, u), None)
        picked = self._select_display_result(name)
        if picked is not None:
            self.results[name] = picked[1]
        self._source_cache.pop(name, None)

        self._rendered_source_for = None
        self._rendered_artifacts_for = None
        self._update_header_subtitle()
        leaf = self._leaf_nodes.get(name)
        if not self.failures_only and leaf is not None:
            leaf.set_label(self._make_leaf_label(name))
            grp = _group_name(name)
            grp_node = self._group_nodes.get(grp)
            if grp_node is not None:
                items = [c for c in self.cases if _group_name(c.name) == grp and c.name in self._leaf_nodes]
                grp_label, _ = self._make_group_label(grp, items)
                grp_node.set_label(grp_label)
        else:
            self._rebuild_tree()
        self._update_summary_tab()
        self._show_test(name)

    @on(Tree.NodeHighlighted, "#test-tree")
    def _on_tree_highlighted(self, event: Tree.NodeHighlighted[str | None]) -> None:
        if event.node.data and event.node.data != self.selected_name:
            self._show_test(event.node.data)

    @on(Tree.NodeSelected, "#test-tree")
    def _on_tree_selected(self, event: Tree.NodeSelected[str | None]) -> None:
        if event.node.data:
            self._show_test(event.node.data)

    @on(Input.Changed, "#filter-input")
    def _on_filter_changed(self) -> None:
        if self._filter_timer is not None:
            self._filter_timer.stop()
        self._filter_timer = self.set_timer(0.08, self._rebuild_tree)

    @on(Input.Submitted, "#filter-input")
    def _on_filter_submitted(self) -> None:
        if self._filter_timer is not None:
            self._filter_timer.stop()
            self._filter_timer = None
            self._rebuild_tree()
        self.query_one("#test-tree", Tree).focus()

    @on(TabbedContent.TabActivated, "#detail-tabs")
    def _on_tab_activated(self, event: TabbedContent.TabActivated) -> None:
        if event.tabbed_content.id != "detail-tabs":
            return
        if self.selected_name:
            self._render_active_tab_for(self.selected_name)

    def action_cycle_unit(self) -> None:
        idx = TIME_UNITS.index(self.unit)
        self.unit = TIME_UNITS[(idx + 1) % len(TIME_UNITS)]
        if not self._busy:
            self._update_header_subtitle()
        self._refresh_tree_labels_in_place()
        self._update_summary_tab()
        if self.selected_name:
            self._render_active_tab_for(self.selected_name)

    def action_toggle_mode(self) -> None:
        if len(self.modes) < 2:
            self.notify("Single worker mode (--worker)")
            return
        idx = self.modes.index(self.view_mode)
        self.view_mode = self.modes[(idx + 1) % len(self.modes)]
        self._recompute_combined_results()
        if not self._busy:
            self._update_header_subtitle()
        self._refresh_tree_labels_in_place()
        self._update_summary_tab()
        if self.selected_name:
            self._render_active_tab_for(self.selected_name)

    def action_cursor_down(self) -> None:
        tree = self.query_one("#test-tree", Tree)
        if tree.has_focus:
            tree.action_cursor_down()

    def action_cursor_up(self) -> None:
        tree = self.query_one("#test-tree", Tree)
        if tree.has_focus:
            tree.action_cursor_up()

    def action_focus_filter(self) -> None:
        self.query_one("#filter-input", Input).focus()

    def action_blur_filter(self) -> None:
        self.query_one("#test-tree", Tree).focus()

    def action_shrink_left(self) -> None:
        self.set_split_pct(self.left_pct - 4)

    def action_widen_left(self) -> None:
        self.set_split_pct(self.left_pct + 4)

    def action_rerun_selected(self) -> None:
        if self.selected_name:
            self._start_run_single(self.selected_name, update=False)

    def action_update_selected(self) -> None:
        if self.selected_name:
            self._start_run_single(self.selected_name, update=True)

    def action_rerun_all(self) -> None:
        self._start_run_all(rebuild=False)

    def action_rebuild_and_run(self) -> None:
        self._start_run_all(rebuild=True)

    def action_toggle_failures_only(self) -> None:
        self.failures_only = not self.failures_only
        if not self._busy:
            self._update_header_subtitle()
        self._rebuild_tree()

    def action_tab_1(self) -> None:
        self.query_one("#detail-tabs", TabbedContent).active = "tab-status"

    def action_tab_2(self) -> None:
        self.query_one("#detail-tabs", TabbedContent).active = "tab-source"

    def action_tab_3(self) -> None:
        self.query_one("#detail-tabs", TabbedContent).active = "tab-artifacts"

    def action_tab_4(self) -> None:
        self.query_one("#detail-tabs", TabbedContent).active = "tab-summary"


def run_tui(
    cases_dir: Path,
    project_root: Path,
    targets: list[tuple[str, Path]],
    timeout_ms: int = 2000,
    unit: str = "auto",
    explicit_worker: str | None = None,
    selection: TestSelection | None = None,
    config_label: str | None = None,
    skipped_count: int = 0,
) -> int:
    app = ZenithTestExplorer(
        cases_dir=cases_dir,
        project_root=project_root,
        targets=targets,
        timeout_ms=timeout_ms,
        unit=unit,
        explicit_worker=explicit_worker,
        selection=selection,
        config_label=config_label,
        skipped_count=skipped_count,
    )
    try:
        app.run()
    finally:
        app._close_workers()
    has_failures = any(
        r.status not in ("PASS", "UPDATED")
        for res_map in app.mode_results.values()
        for r in res_map.values()
    )
    return 1 if has_failures else 0
