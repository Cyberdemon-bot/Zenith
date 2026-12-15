from __future__ import annotations

import difflib
import json
import os
from pathlib import Path
from typing import TYPE_CHECKING

from .planner import Mismatch, TestRunResult
from .testcase import EXPECTED_ERRORS_MARKER, render_errors

if TYPE_CHECKING:
    from rich.console import Console
    from rich.panel import Panel
    from rich.table import Table
    from rich.text import Text

    _HAS_RICH = True
else:
    try:
        from rich.console import Console
        from rich.panel import Panel
        from rich.table import Table
        from rich.text import Text

        _HAS_RICH = True
    except ImportError:
        _HAS_RICH = False


TIME_UNITS: tuple[str, ...] = ("auto", "us", "ms")

STATUS_STYLES: dict[str, str] = {
    "PASS": "green",
    "UPDATED": "cyan",
    "FAIL": "red",
    "TIMEOUT": "yellow",
    "CRASH": "bold red",
    "ERROR": "red",
}

STATUS_ANSI: dict[str, str] = {
    "PASS": "32",
    "UPDATED": "36",
    "FAIL": "31",
    "TIMEOUT": "33",
    "CRASH": "1;31",
    "ERROR": "31",
}


def format_duration(us: int, unit: str = "auto") -> str:
    if unit == "us":
        return "<1µs" if us <= 0 else f"{us}µs"
    if unit == "ms":
        return f"{us / 1000.0:.2f}ms"
    # auto
    if us <= 0:
        return "<1µs"
    if us < 1000:
        return f"{us}µs"
    return f"{us / 1000.0:.2f}ms"


def format_wall_ms(wall_ms: float, unit: str = "auto") -> str:
    if unit == "us":
        return f"{int(round(wall_ms * 1000.0))}µs"
    if unit == "ms":
        return f"{wall_ms:.2f}ms"
    if wall_ms < 1.0:
        us = int(round(wall_ms * 1000.0))
        return "<1µs" if us <= 0 else f"{us}µs"
    return f"{wall_ms:.2f}ms"


def _fmt_pipeline(timings_us: list[tuple[str, int]], unit: str) -> str:
    if not timings_us:
        return ""
    return "[" + ", ".join(f"{name}: {format_duration(us, unit)}" for name, us in timings_us) + "]"


def format_diff_lines(expected: str, actual: str, section: str, context: int = 2) -> list[str]:
    exp_lines = expected.splitlines() if expected else []
    act_lines = actual.splitlines() if actual else []
    return list(
        difflib.unified_diff(
            exp_lines,
            act_lines,
            fromfile=f"expected ({section})",
            tofile=f"actual ({section})",
            lineterm="",
            n=context,
        )
    )


def append_diff_rich(
    out: Text,
    expected: str,
    actual: str,
    section: str,
    context: int = 2,
) -> None:
    for dl in format_diff_lines(expected, actual, section, context=context):
        if dl.startswith("+") and not dl.startswith("+++"):
            out.append("  " + dl + "\n", style="green")
        elif dl.startswith("-") and not dl.startswith("---"):
            out.append("  " + dl + "\n", style="red")
        elif dl.startswith("@@"):
            out.append("  " + dl + "\n", style="cyan")
        else:
            out.append("  " + dl + "\n", style="dim")


class Reporter:
    def __init__(
        self,
        use_color: bool = True,
        verbose: bool = False,
        dump: bool = False,
        unit: str = "auto",
    ) -> None:
        if os.environ.get("NO_COLOR"):
            use_color = False
        self.use_color = use_color
        self.verbose = verbose
        self.dump = dump
        self.unit = unit
        self._console: Console | None = Console(no_color=not use_color, highlight=False) if _HAS_RICH else None

    def _c(self, code: str, text: str) -> str:
        if not self.use_color:
            return text
        return f"\033[{code}m{text}\033[0m"

    def print_mode_header(self, mode: str) -> None:
        banner = f"=== [{mode.upper()}] ==="
        if self._console is not None:
            self._console.print(Text(banner, style="bold cyan"))
        else:
            print(self._c("1;36", banner))

    def report_all(self, results: list[TestRunResult], wall_ms: float, mode: str | None = None) -> None:
        if self.verbose:
            self._print_verbose_table(results)

        if self.dump:
            for r in results:
                self._print_dump(r)

        problematic = [r for r in results if r.status not in ("PASS", "UPDATED")]
        for r in problematic:
            self._print_problem(r)

        self._print_summary(results, wall_ms, mode=mode)

    def _print_verbose_table(self, results: list[TestRunResult]) -> None:
        if self._console is not None:
            table = Table(show_header=True, header_style="bold", box=None, pad_edge=False)
            table.add_column("STATUS", width=10)
            table.add_column("TEST CASE", min_width=36)
            table.add_column("C++ TIME", justify="right", width=9)
            table.add_column("PIPELINE")
            for r in results:
                st = STATUS_STYLES.get(r.status, "white")
                table.add_row(
                    Text(f"[{r.status}]", style=st),
                    r.name,
                    format_duration(r.total_cpp_us, self.unit),
                    _fmt_pipeline(r.timings_us, self.unit),
                )
            self._console.print(table)
            return

        name_w = max(10, *(len(r.name) for r in results)) if results else 40
        print(f"{'STATUS':<10} {'TEST CASE':<{name_w}} {'TIME':>8}  PIPELINE")
        print("-" * (name_w + 32))
        for r in results:
            tag = self._c(STATUS_ANSI.get(r.status, "0"), f"[{r.status}]")
            pad = " " * max(0, 10 - len(r.status) - 2)
            dur = format_duration(r.total_cpp_us, self.unit)
            print(f"{tag}{pad} {r.name:<{name_w}} {dur:>8}  {_fmt_pipeline(r.timings_us, self.unit)}")

    def _print_dump(self, r: TestRunResult) -> None:
        if not r.outputs and not r.errors:
            return
        lines: list[str] = [f"\n=== DUMP: {r.name} ==="]
        if r.errors:
            lines.append(EXPECTED_ERRORS_MARKER)
            lines.append(render_errors(r.errors))
        for marker, body in r.outputs.items():
            lines.append(marker)
            lines.append(body)
        text = "\n".join(lines)
        if self._console is not None:
            self._console.print(text, markup=False, highlight=False)
        else:
            print(text)

    def _print_problem(self, r: TestRunResult) -> None:
        dur = format_duration(r.total_cpp_us, self.unit)
        pipe_str = _fmt_pipeline(r.timings_us, self.unit)
        if self._console is not None:
            lines: list[Text] = []
            if r.status == "TIMEOUT":
                lines.append(Text(f"Killed while executing: {r.last_cmd}", style="yellow"))
                if r.timings_us:
                    lines.append(Text(f"Completed before hang: {pipe_str}", style="dim"))
                if r.stderr:
                    lines.append(Text(f"stderr:\n{r.stderr}", style="red"))
            elif r.status == "CRASH":
                lines.append(Text(f"Worker crashed ({r.crash_signal}) during: {r.last_cmd}", style="bold red"))
                if r.timings_us:
                    lines.append(Text(f"Completed before crash: {pipe_str}", style="dim"))
                if r.stderr:
                    lines.append(Text(f"stderr:\n{r.stderr}", style="red"))
            elif r.status == "ERROR":
                lines.append(Text(f"Fatal error: {r.fatal_error}", style="red"))
                if r.last_cmd:
                    lines.append(Text(f"Command: {r.last_cmd}", style="dim"))
            else:
                if r.timings_us:
                    lines.append(Text(f"Pipeline: {pipe_str}", style="dim"))
                for m in r.mismatches:
                    lines.append(Text(f"{m.section} mismatch:", style="bold"))
                    diff_text = Text()
                    append_diff_rich(diff_text, m.expected, m.actual, m.section, context=2)
                    if diff_text.plain:
                        diff_text.rstrip()
                        lines.append(diff_text)

            body = Text("\n").join(lines)
            border = "yellow" if r.status == "TIMEOUT" else "red"
            self._console.print(Panel(body, title=f"[{r.status}] {r.name} ({dur})", border_style=border))
            return

        header_color = "33" if r.status == "TIMEOUT" else "31"
        print(f"\n{self._c(header_color, f'[{r.status}]')} {r.name} ({dur})")
        if r.status == "TIMEOUT":
            print(f"  Killed while executing: {r.last_cmd}")
            if r.timings_us:
                print(f"  Completed before hang:  {pipe_str}")
            if r.stderr:
                print(f"  stderr:\n{r.stderr}")
        elif r.status == "CRASH":
            print(f"  Worker crashed ({r.crash_signal}) during: {r.last_cmd}")
            if r.timings_us:
                print(f"  Completed before crash: {pipe_str}")
            if r.stderr:
                print(f"  stderr:\n{r.stderr}")
        elif r.status == "ERROR":
            print(f"  Fatal error: {r.fatal_error}")
            if r.last_cmd:
                print(f"  Command: {r.last_cmd}")
        else:
            if r.timings_us:
                print(f"  Pipeline: {pipe_str}")
            for m in r.mismatches:
                print(f"  {m.section} mismatch:")
                for dl in format_diff_lines(m.expected, m.actual, m.section, context=2):
                    if dl.startswith("+") and not dl.startswith("+++"):
                        print("    " + self._c("32", dl))
                    elif dl.startswith("-") and not dl.startswith("---"):
                        print("    " + self._c("31", dl))
                    elif dl.startswith("@@"):
                        print("    " + self._c("36", dl))
                    else:
                        print("    " + dl)

    def _print_summary(self, results: list[TestRunResult], wall_ms: float, mode: str | None = None) -> None:
        total = len(results)
        passed = sum(1 for r in results if r.status == "PASS")
        updated = sum(1 for r in results if r.status == "UPDATED")
        failed = sum(1 for r in results if r.status == "FAIL")
        timeouts = sum(1 for r in results if r.status == "TIMEOUT")
        crashes = sum(1 for r in results if r.status == "CRASH")
        errors = sum(1 for r in results if r.status == "ERROR")
        total_cpp_us = sum(r.total_cpp_us for r in results)

        slowest = max(results, key=lambda r: r.total_cpp_us) if results else None

        parts = [f"{passed + updated}/{total} passed"]
        if updated:
            parts.append(f"{updated} updated")
        if failed:
            parts.append(f"{failed} failed")
        if timeouts:
            parts.append(f"{timeouts} timeout")
        if crashes:
            parts.append(f"{crashes} crash")
        if errors:
            parts.append(f"{errors} error")

        timing = f"C++ {format_duration(total_cpp_us, self.unit)} (wall {format_wall_ms(wall_ms, self.unit)})"
        slow_str = (
            f"slowest: {slowest.name} ({format_duration(slowest.total_cpp_us, self.unit)})"
            if slowest
            else ""
        )
        prefix = f"[{mode}] " if mode else ""
        summary = prefix + " | ".join(p for p in [", ".join(parts), timing, slow_str] if p)

        all_ok = (failed + timeouts + crashes + errors) == 0
        if self._console is not None:
            style = "bold green" if all_ok else "bold red"
            self._console.print(Text(summary, style=style))
        else:
            print(self._c("32" if all_ok else "31", summary))

    def print_combined_summary(self, mode_runs: list[tuple[str, list[TestRunResult], float]]) -> None:
        total_cases = sum(len(results) for _, results, _ in mode_runs)
        total_passed = sum(
            sum(1 for r in results if r.status in ("PASS", "UPDATED"))
            for _, results, _ in mode_runs
        )
        total_wall = sum(wall_ms for _, _, wall_ms in mode_runs)
        per_mode = ", ".join(
            f"{m}: {sum(1 for r in results if r.status in ('PASS', 'UPDATED'))}/{len(results)}"
            for m, results, _ in mode_runs
        )
        summary = f"All modes ({per_mode}): {total_passed}/{total_cases} passed (wall {format_wall_ms(total_wall, self.unit)})"
        all_ok = total_passed == total_cases
        if self._console is not None:
            self._console.print(Text(summary, style="bold green" if all_ok else "bold red"))
        else:
            print(self._c("32" if all_ok else "31", summary))


def _build_report_payload(
    results: list[TestRunResult],
    wall_ms: float,
    mode: str | None = None,
) -> dict[str, object]:
    payload: dict[str, object] = {
        "total": len(results),
        "passed": sum(1 for r in results if r.status in ("PASS", "UPDATED")),
        "failed": sum(1 for r in results if r.status not in ("PASS", "UPDATED")),
        "wall_ms": round(wall_ms, 3),
        "cpp_ms": round(sum(r.total_cpp_us for r in results) / 1000.0, 3),
        "cases": [
            {
                "name": r.name,
                "status": r.status,
                "cpp_us": r.total_cpp_us,
                "timings_us": [{"stage": s, "us": us} for s, us in r.timings_us],
                "last_cmd": r.last_cmd,
                "fatal_error": r.fatal_error,
                "crash_signal": r.crash_signal,
            }
            for r in results
        ],
    }
    if mode is not None:
        payload["mode"] = mode
    return payload


def save_json_report(
    path: Path,
    results: list[TestRunResult],
    wall_ms: float,
    mode: str | None = None,
) -> None:
    payload = _build_report_payload(results, wall_ms, mode=mode)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes((json.dumps(payload, indent=2) + "\n").encode("utf-8"))


def save_multi_mode_json_report(
    path: Path,
    mode_runs: list[tuple[str, list[TestRunResult], float]],
) -> None:
    total = sum(len(results) for _, results, _ in mode_runs)
    passed = sum(
        sum(1 for r in results if r.status in ("PASS", "UPDATED"))
        for _, results, _ in mode_runs
    )
    payload = {
        "total": total,
        "passed": passed,
        "failed": total - passed,
        "wall_ms": round(sum(wall_ms for _, _, wall_ms in mode_runs), 3),
        "modes": {
            mode: _build_report_payload(results, wall_ms, mode=mode)
            for mode, results, wall_ms in mode_runs
        },
    }
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes((json.dumps(payload, indent=2) + "\n").encode("utf-8"))
