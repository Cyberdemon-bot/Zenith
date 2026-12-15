from __future__ import annotations

import subprocess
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
from .reporter import TIME_UNITS, append_diff_rich, format_duration, format_wall_ms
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
from .worker import WorkerClient, _find_xmake, resolve_worker_binary


_STATUS_ICON: dict[str, tuple[str, str]] = {
    "PASS": ("✓", "green"),
    "UPDATED": ("↻", "cyan"),
    "FAIL": ("✗", "red"),
    "TIMEOUT": ("⏱", "yellow"),
    "CRASH": ("!", "bold red"),
    "ERROR": ("!", "red"),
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


def _render_status_detail(tc: TestCase, res: TestRunResult, unit: str) -> Text:
    out = Text()
    icon, style = _STATUS_ICON.get(res.status, ("?", "white"))
    out.append(f"{icon} {res.status} ", style=f"bold {style}")
    out.append(tc.name, style="bold")
    out.append(f"  ({tc.kind}, C++ {format_duration(res.total_cpp_us, unit)})\n\n", style="dim")

    if res.status == "TIMEOUT":
        out.append("Killed while executing: ", style="bold yellow")
        out.append(f"{res.last_cmd}\n", style="yellow")
        if res.stderr:
            out.append("\nstderr:\n", style="bold red")
            out.append(res.stderr + "\n", style="red")
        out.append("\nCompleted stages before hang:\n", style="bold")
        out.append_text(_timing_bars(res.timings_us, unit))
        return out

    if res.status == "CRASH":
        out.append(f"Worker crashed ({res.crash_signal}) during: ", style="bold red")
        out.append(f"{res.last_cmd}\n", style="red")
        if res.stderr:
            out.append("\nstderr:\n", style="bold red")
            out.append(res.stderr + "\n", style="red")
        out.append("\nCompleted stages before crash:\n", style="bold")
        out.append_text(_timing_bars(res.timings_us, unit))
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
    out.append_text(_timing_bars(res.timings_us, unit))
    return out


@dataclass
class _RunSnapshot:
    passed: int
    total: int
    cpp_us: int
    wall_ms: float
    stage_totals: dict[str, int] = field(default_factory=dict)


def _make_snapshot(results: list[TestRunResult], wall_ms: float) -> _RunSnapshot:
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


def _render_summary(
    results: list[TestRunResult],
    wall_ms: float,
    unit: str,
    prev: _RunSnapshot | None = None,
) -> Text:
    out = Text()
    total = len(results)
    passed = sum(1 for r in results if r.status in ("PASS", "UPDATED"))
    failed = sum(1 for r in results if r.status == "FAIL")
    timeouts = sum(1 for r in results if r.status == "TIMEOUT")
    crashes = sum(1 for r in results if r.status == "CRASH")
    errors = sum(1 for r in results if r.status == "ERROR")
    total_cpp_us = sum(r.total_cpp_us for r in results)

    all_ok = (failed + timeouts + crashes + errors) == 0
    out.append("Suite Summary\n", style="bold underline")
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

    if results:
        sorted_us = sorted(r.total_cpp_us for r in results)
        avg_us = int(round(total_cpp_us / total))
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

    stage_totals: dict[str, int] = defaultdict(int)
    stage_counts: dict[str, int] = defaultdict(int)
    for r in results:
        for stage, us in r.timings_us:
            stage_totals[stage] += us
            stage_counts[stage] += 1
    if stage_totals:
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

    if results:
        out.append("Top 10 Slowest Tests (C++ time):\n", style="bold")
        top10 = sorted(results, key=lambda r: r.total_cpp_us, reverse=True)[:10]
        max_us = top10[0].total_cpp_us or 1
        for r in top10:
            out.append(f"  {r.name:<34} ", style="white")
            _append_bar(out, r.total_cpp_us, max_us, 20, "magenta")
            out.append(f" {format_duration(r.total_cpp_us, unit)}\n", style="dim")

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
        worker_bin: Path,
        timeout_ms: int = 2000,
        unit: str = "auto",
        explicit_worker: str | None = None,
    ) -> None:
        super().__init__()
        self.cases_dir = cases_dir
        self.project_root = project_root
        self.worker_bin = worker_bin
        self._explicit_worker = explicit_worker
        self.timeout_ms = timeout_ms
        self.unit = unit

        self.worker = WorkerClient(worker_bin, cwd=project_root)
        self._worker_lock = threading.Lock()
        self.cases: list[TestCase] = []
        self.case_map: dict[str, TestCase] = {}
        self.results: dict[str, TestRunResult] = {}
        self.wall_ms: float = 0.0
        self._prev_snapshot: _RunSnapshot | None = None
        self.failures_only: bool = False
        self.selected_name: str | None = None
        self.left_pct: int = 34
        self._busy: bool = False

        # Render caches (eliminates redundant Pygments/difflib/Text work on j/k navigation)
        self._status_cache: dict[tuple[str, str], Text] = {}
        self._source_cache: dict[str, Syntax] = {}
        self._artifact_cache: dict[str, dict[str, str]] = {}
        self._leaf_nodes: dict[str, TreeNode[str | None]] = {}
        self._group_nodes: dict[str, TreeNode[str | None]] = {}
        self._filter_timer: Timer | None = None
        self._rendered_source_for: str | None = None
        self._rendered_artifacts_for: str | None = None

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

    def on_unmount(self) -> None:
        self.workers.cancel_all()
        with self._worker_lock:
            self.worker.close()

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
        new_bin: Path | None = None
        try:
            if rebuild:
                self._call_ui(self._set_subtitle, "Building TestWorker...")
                try:
                    xmake = _find_xmake()
                    proc = subprocess.run(
                        [xmake, "build", "TestWorker"],
                        cwd=str(self.project_root),
                        capture_output=True,
                        text=True,
                    )
                    if proc.returncode != 0:
                        err_text = (proc.stderr or proc.stdout).strip()
                        self._call_ui(self._show_build_error, err_text)
                        return
                    new_bin = resolve_worker_binary(
                        explicit_path=self._explicit_worker,
                        project_root=self.project_root,
                    )
                except Exception as exc:
                    self._call_ui(self._show_build_error, str(exc))
                    return
                with self._worker_lock:
                    self.worker.restart(binary_path=new_bin)

            self._call_ui(self._set_subtitle, "Running tests...")
            cases = discover_test_cases(self.cases_dir)
            new_results: dict[str, TestRunResult] = {}
            t0 = time.perf_counter()
            with self._worker_lock:
                for tc in cases:
                    new_results[tc.name] = run_test_case(
                        self.worker, tc, timeout_ms=self.timeout_ms
                    )
            wall_ms = (time.perf_counter() - t0) * 1000.0
            self._call_ui(self._apply_all_results, cases, new_results, wall_ms, new_bin)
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

    def _apply_all_results(
        self,
        cases: list[TestCase],
        new_results: dict[str, TestRunResult],
        wall_ms: float,
        new_bin: Path | None = None,
    ) -> None:
        self._busy = False
        if new_bin is not None:
            self.worker_bin = new_bin
        if self.results:
            prev_list = [self.results[tc.name] for tc in self.cases if tc.name in self.results]
            self._prev_snapshot = _make_snapshot(prev_list, self.wall_ms)
        self.cases = cases
        self.case_map = {tc.name: tc for tc in cases}
        self.results = new_results
        self._status_cache.clear()
        self._source_cache.clear()
        self._artifact_cache.clear()
        self._rendered_source_for = None
        self._rendered_artifacts_for = None
        self.wall_ms = wall_ms
        self._update_header_subtitle()
        self._rebuild_tree()
        self._update_summary_tab()
        if self.selected_name and self.selected_name in self.case_map:
            self._show_test(self.selected_name)
        else:
            self._show_empty_selection()

    def _update_header_subtitle(self) -> None:
        res_list = list(self.results.values())
        total = len(res_list)
        passed = sum(1 for r in res_list if r.status in ("PASS", "UPDATED"))
        cpp_us = sum(r.total_cpp_us for r in res_list)
        flags: list[str] = [f"unit:{self.unit}"]
        if self.failures_only:
            flags.append("FAILS ONLY")
        self.sub_title = (
            f"{passed}/{total} passed | "
            f"C++ {format_duration(cpp_us, self.unit)} "
            f"(wall {format_wall_ms(self.wall_ms, self.unit)}) "
            f"[{' · '.join(flags)}]"
        )

    def _make_leaf_label(self, name: str) -> Text:
        res = self.results.get(name)
        status = res.status if res else "PASS"
        icon, style = _STATUS_ICON.get(status, ("?", "white"))
        leaf_label = Text()
        leaf_label.append(f"{icon} ", style=style)
        leaf_label.append(name, style="white" if status in ("PASS", "UPDATED") else style)
        if res is not None:
            leaf_label.append(f" {format_duration(res.total_cpp_us, self.unit)}", style="dim")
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
        res_list = [self.results[tc.name] for tc in self.cases if tc.name in self.results]
        self.query_one("#summary-view", Static).update(
            _render_summary(res_list, self.wall_ms, self.unit, prev=self._prev_snapshot)
        )

    def _render_active_tab_for(self, name: str) -> None:
        tc = self.case_map.get(name)
        res = self.results.get(name)
        if tc is None or res is None:
            return

        active_tab = self.query_one("#detail-tabs", TabbedContent).active

        if active_tab == "tab-status":
            key = (name, self.unit)
            cached = self._status_cache.get(key)
            if cached is None:
                cached = _render_status_detail(tc, res, self.unit)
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
            if self._rendered_artifacts_for == name:
                return
            cached = self._artifact_cache.get(name)
            if cached is not None:
                self._apply_artifacts(name, cached)
                return
            if _has_all_executed_artifacts(res):
                outputs = dict(res.outputs)
                self._artifact_cache[name] = outputs
                self._apply_artifacts(name, outputs)
                return
            self._set_artifacts_loading(name)
            self._load_artifacts_for(name, tc)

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

    def _apply_artifacts(self, name: str, outputs: dict[str, str]) -> None:
        if self.selected_name != name:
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
        self._rendered_artifacts_for = name

    @work(thread=True, exclusive=True, group="artifacts")
    def _load_artifacts_for(self, name: str, tc: TestCase) -> None:
        if self.selected_name != name or self._busy:
            return
        with self._worker_lock:
            if self.selected_name != name or self._busy:
                return
            res = run_test_case(self.worker, tc, timeout_ms=self.timeout_ms, dump=True)
        outputs = dict(res.outputs)
        cacheable = res.status not in ("ERROR", "CRASH", "TIMEOUT")
        self._call_ui(self._finish_artifacts, name, outputs, cacheable)

    def _finish_artifacts(self, name: str, outputs: dict[str, str], cacheable: bool) -> None:
        if cacheable:
            self._artifact_cache[name] = outputs
        self._apply_artifacts(name, outputs)

    @work(thread=True, exclusive=True, group="runner")
    def _run_single(self, name: str, path: Path, update: bool = False) -> None:
        try:
            tc = load_test_case(path, self.cases_dir)
            with self._worker_lock:
                res = run_test_case(self.worker, tc, timeout_ms=self.timeout_ms, update=update)
            self._call_ui(self._after_single_run, name, tc, res)
        finally:
            self._call_ui(self._finish_busy)

    def _after_single_run(self, name: str, tc: TestCase, res: TestRunResult) -> None:
        self._busy = False
        self.case_map[name] = tc
        self.cases = [tc if c.name == name else c for c in self.cases]
        self.results[name] = res
        self._source_cache.pop(name, None)
        self._artifact_cache.pop(name, None)
        for u in TIME_UNITS:
            self._status_cache.pop((name, u), None)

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
    worker_bin: Path,
    timeout_ms: int = 2000,
    unit: str = "auto",
    explicit_worker: str | None = None,
) -> int:
    app = ZenithTestExplorer(
        cases_dir=cases_dir,
        project_root=project_root,
        worker_bin=worker_bin,
        timeout_ms=timeout_ms,
        unit=unit,
        explicit_worker=explicit_worker,
    )
    app.run()
    has_failures = any(r.status not in ("PASS", "UPDATED") for r in app.results.values())
    return 1 if has_failures else 0
