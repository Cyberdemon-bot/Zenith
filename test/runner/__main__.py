from __future__ import annotations

import argparse
import sys
import time
from pathlib import Path

# Support running directly via `python3 test/runner` as well as `python3 -m test.runner`
_pkg_parent = str(Path(__file__).resolve().parent.parent.parent)
if _pkg_parent not in sys.path:
    sys.path.insert(0, _pkg_parent)

from test.runner.planner import TestRunResult, run_test_case
from test.runner.reporter import TIME_UNITS, Reporter, save_json_report
from test.runner.testcase import discover_test_cases
from test.runner.worker import WorkerClient, resolve_worker_binary


def parse_args(argv: list[str]) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        prog="test/runner",
        description=(
            "Zenith test runner. Launches the interactive Textual TUI by default; "
            "pass --no-ui to run in fast CLI mode without importing Textual."
        ),
    )
    parser.add_argument(
        "dir",
        nargs="?",
        default="test/cases",
        help="Directory containing .test files (default: test/cases)",
    )
    parser.add_argument(
        "-t", "--timeout",
        type=int,
        default=2000,
        help="Per-command timeout in ms (default: 2000)",
    )
    parser.add_argument(
        "--unit",
        choices=TIME_UNITS,
        default="auto",
        help="Time display unit: auto, us, or ms (default: auto)",
    )
    parser.add_argument(
        "--build",
        action="store_true",
        help="Build TestWorker via xmake before running",
    )
    parser.add_argument(
        "--worker",
        default=None,
        help="Explicit path to TestWorker binary",
    )

    cli_group = parser.add_argument_group(
        "CLI mode options (require --no-ui)",
        "These flags are strictly rejected unless --no-ui is passed.",
    )
    cli_group.add_argument(
        "--no-ui",
        action="store_true",
        help="Run in fast CLI mode without importing Textual",
    )
    cli_group.add_argument("-f", "--filter", default=None, help="Filter test names by substring or regex")
    cli_group.add_argument("-u", "--update", action="store_true", help="Update expected sections in .test files")
    cli_group.add_argument("-v", "--verbose", action="store_true", help="Print full table for every test case")
    cli_group.add_argument("-d", "--dump", action="store_true", help="Dump all intermediate artifacts")
    cli_group.add_argument("--fail-fast", action="store_true", help="Stop on first failing/crashed/timed-out test")
    cli_group.add_argument("--no-color", action="store_true", help="Disable ANSI color output")
    cli_group.add_argument("--save", default=None, help="Save structured JSON timing/status report to file")

    args = parser.parse_args(argv)

    if not args.no_ui:
        cli_only_used: list[str] = []
        if args.filter is not None:
            cli_only_used.append("--filter")
        if args.update:
            cli_only_used.append("--update")
        if args.verbose:
            cli_only_used.append("--verbose")
        if args.dump:
            cli_only_used.append("--dump")
        if args.fail_fast:
            cli_only_used.append("--fail-fast")
        if args.no_color:
            cli_only_used.append("--no-color")
        if args.save is not None:
            cli_only_used.append("--save")
        if cli_only_used:
            parser.error(f"Option(s) {', '.join(cli_only_used)} require --no-ui.")

    return args


def main(argv: list[str] | None = None) -> int:
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            try:
                stream.reconfigure(encoding="utf-8", errors="replace")
            except Exception:
                pass
    args = parse_args(sys.argv[1:] if argv is None else argv)
    project_root = Path(__file__).resolve().parent.parent.parent
    cases_dir = Path(args.dir)
    if not cases_dir.is_dir():
        print(f"Test directory not found: {cases_dir}", file=sys.stderr)
        return 2

    try:
        worker_bin = resolve_worker_binary(
            explicit_path=args.worker,
            build_first=args.build,
            project_root=project_root,
        )
    except Exception as exc:
        print(f"Error: {exc}", file=sys.stderr)
        return 2

    if not args.no_ui and sys.stdin.isatty() and sys.stdout.isatty():
        try:
            from test.runner.tui import run_tui
        except ImportError:
            pass
        else:
            return run_tui(
                cases_dir=cases_dir,
                project_root=project_root,
                worker_bin=worker_bin,
                timeout_ms=args.timeout,
                unit=args.unit,
            )

    cases = discover_test_cases(cases_dir, filter_pattern=args.filter)
    if not cases:
        print("No matching test cases found.")
        return 0

    reporter = Reporter(
        use_color=not args.no_color,
        verbose=args.verbose,
        dump=args.dump,
        unit=args.unit,
    )
    results: list[TestRunResult] = []

    t0 = time.perf_counter()
    worker = WorkerClient(worker_bin, cwd=project_root)
    try:
        for tc in cases:
            res = run_test_case(
                worker,
                tc,
                timeout_ms=args.timeout,
                update=args.update,
                dump=args.dump,
            )
            results.append(res)
            if args.fail_fast and res.status not in ("PASS", "UPDATED"):
                break
    finally:
        worker.close()

    wall_ms = (time.perf_counter() - t0) * 1000.0
    reporter.report_all(results, wall_ms)

    if args.save:
        save_json_report(Path(args.save), results, wall_ms)

    has_failures = any(r.status not in ("PASS", "UPDATED") for r in results)
    return 1 if has_failures else 0


if __name__ == "__main__":
    raise SystemExit(main())
