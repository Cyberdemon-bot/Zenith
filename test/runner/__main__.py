from __future__ import annotations

import argparse
import io
import sys
import threading
import time
from concurrent.futures import ThreadPoolExecutor
from contextlib import suppress
from pathlib import Path

# Support running directly via `python3 test/runner` as well as `python3 -m test.runner`
_pkg_parent = str(Path(__file__).resolve().parent.parent.parent)
if _pkg_parent not in sys.path:
    sys.path.insert(0, _pkg_parent)

from test.runner.config import ConfigError, resolve_run_options
from test.runner.planner import TestRunResult, run_test_case
from test.runner.reporter import (
    TIME_UNITS,
    Reporter,
    save_json_report,
    save_multi_mode_json_report,
)
from test.runner.testcase import TestCase, discover_test_cases, list_test_paths
from test.runner.worker import WorkerClient, resolve_worker_binaries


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
        default=None,
        help="Directory containing .test files (default: test/cases)",
    )
    config_group = parser.add_mutually_exclusive_group()
    config_group.add_argument(
        "--config",
        default=None,
        metavar="PATH",
        help="Runner TOML config file (default: test/runner.toml if present)",
    )
    config_group.add_argument(
        "--no-config",
        action="store_true",
        help="Ignore test/runner.toml and use built-in defaults",
    )
    parser.add_argument(
        "-t",
        "--timeout",
        type=int,
        default=None,
        help="Per-command timeout in ms, 0 to disable (default: 2000; config may override)",
    )
    parser.add_argument(
        "--unit",
        choices=TIME_UNITS,
        default=None,
        help="Time display unit: auto, us, or ms (default: auto; config may override)",
    )
    parser.add_argument(
        "--build",
        action="store_true",
        help="Build debug and release TestWorker binaries via xmake before running",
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
    cli_group.add_argument(
        "-f", "--filter", default=None, help="Filter test names by substring or regex"
    )
    cli_group.add_argument(
        "-u",
        "--update",
        action="store_true",
        help="Update expected sections in .test files",
    )
    cli_group.add_argument(
        "-v",
        "--verbose",
        action="store_true",
        help="Print full table for every test case",
    )
    cli_group.add_argument(
        "-d", "--dump", action="store_true", help="Dump all intermediate artifacts"
    )
    cli_group.add_argument(
        "--fail-fast",
        action="store_true",
        help="Stop on first failing/crashed/timed-out test",
    )
    cli_group.add_argument(
        "--no-color", action="store_true", help="Disable ANSI color output"
    )
    cli_group.add_argument(
        "-j",
        "--jobs",
        type=int,
        default=None,
        help="Number of parallel TestWorker processes",
    )
    cli_group.add_argument(
        "--save", default=None, help="Save structured JSON timing/status report to file"
    )

    args = parser.parse_args(argv)

    if args.timeout is not None and args.timeout < 0:
        parser.error("--timeout must be >= 0.")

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
        if args.jobs is not None:
            cli_only_used.append("--jobs")
        if args.save is not None:
            cli_only_used.append("--save")
        if cli_only_used:
            parser.error(f"Option(s) {', '.join(cli_only_used)} require --no-ui.")

    if args.jobs is not None and args.jobs < 1:
        parser.error("--jobs must be >= 1.")

    return args


def _run_suite(
    cases: list[TestCase],
    worker_bin: Path,
    project_root: Path,
    args: argparse.Namespace,
    *,
    update: bool = False,
) -> tuple[list[TestRunResult], float]:
    results: list[TestRunResult] = []
    jobs = min(args.jobs or 1, len(cases))

    t0 = time.perf_counter()
    if jobs == 1:
        with WorkerClient(worker_bin, cwd=project_root) as worker:
            for tc in cases:
                res = run_test_case(
                    worker,
                    tc,
                    timeout_ms=args.timeout,
                    update=update,
                    dump=args.dump,
                )
                results.append(res)
                if args.fail_fast and res.status not in ("PASS", "UPDATED"):
                    break
    else:
        thread_local = threading.local()
        workers: list[WorkerClient] = []
        workers_lock = threading.Lock()
        stop_event = threading.Event()

        def _get_worker() -> WorkerClient:
            w: WorkerClient | None = getattr(thread_local, "worker", None)
            if w is None:
                w = WorkerClient(worker_bin, cwd=project_root)
                thread_local.worker = w
                with workers_lock:
                    workers.append(w)
            return w

        def _run_one(tc: TestCase) -> TestRunResult | None:
            if args.fail_fast and stop_event.is_set():
                return None
            res = run_test_case(
                _get_worker(),
                tc,
                timeout_ms=args.timeout,
                update=update,
                dump=args.dump,
            )
            if args.fail_fast and res.status not in ("PASS", "UPDATED"):
                stop_event.set()
            return res

        try:
            with ThreadPoolExecutor(max_workers=jobs) as pool:
                for res in pool.map(_run_one, cases):
                    if res is not None:
                        results.append(res)
        finally:
            for w in workers:
                w.close()

    wall_ms = (time.perf_counter() - t0) * 1000.0
    return results, wall_ms


def main(argv: list[str] | None = None) -> int:
    for stream in (sys.stdout, sys.stderr):
        if isinstance(stream, io.TextIOWrapper):
            with suppress(AttributeError, OSError, ValueError):
                stream.reconfigure(encoding="utf-8", errors="replace")
    args = parse_args(sys.argv[1:] if argv is None else argv)
    project_root = Path(__file__).resolve().parent.parent.parent
    try:
        options = resolve_run_options(args, project_root)
    except ConfigError as exc:
        print(f"Error: {exc}", file=sys.stderr)
        return 2

    cases_dir = (
        Path(args.dir) if args.dir is not None else (project_root / "test" / "cases")
    )
    if not cases_dir.is_dir():
        print(f"Test directory not found: {cases_dir}", file=sys.stderr)
        return 2

    entries = list_test_paths(cases_dir)
    all_ids = [name for name, _ in entries]
    selection = options.selection
    selected_ids, skipped = selection.partition(all_ids)
    if (
        options.config_has_selection
        and args.filter is None
        and not selected_ids
    ):
        print(
            "Error: test selection in config matched no tests "
            f"({len(all_ids)} discovered).",
            file=sys.stderr,
        )
        return 2

    if options.config_path is not None:
        try:
            config_display = options.config_path.relative_to(project_root)
        except ValueError:
            config_display = options.config_path
        if args.filter is not None:
            summary = "selection overridden by --filter"
        else:
            summary = f"selected {len(selected_ids)}/{len(all_ids)}"
            if skipped:
                summary += f", skipped {len(skipped)}"
        print(f"Config: {config_display} ({summary})")
        if args.verbose and args.filter is None:
            for test_id, reason in skipped:
                print(f"  skip {test_id}: {reason}")

    args.timeout = options.timeout_ms
    args.unit = options.unit

    try:
        targets = resolve_worker_binaries(
            explicit_path=args.worker,
            build_first=args.build,
            project_root=project_root,
            modes=options.modes,
        )
    except Exception as exc:
        print(f"Error: {exc}", file=sys.stderr)
        return 2

    if not args.no_ui and sys.stdin.isatty() and sys.stdout.isatty():
        try:
            from test.runner.tui import run_tui
        except ModuleNotFoundError as exc:
            top_pkg = (exc.name or "").split(".", 1)[0]
            if top_pkg not in ("textual", "rich"):
                raise
            print(
                f"TUI unavailable ({exc}); falling back to CLI mode.", file=sys.stderr
            )
        else:
            config_label = None
            if options.config_path is not None:
                try:
                    config_label = str(options.config_path.relative_to(project_root))
                except ValueError:
                    config_label = str(options.config_path)
            return run_tui(
                cases_dir=cases_dir,
                project_root=project_root,
                targets=targets,
                timeout_ms=args.timeout,
                unit=args.unit,
                explicit_worker=args.worker,
                selection=selection,
                config_label=config_label,
                skipped_count=len(skipped),
            )

    cases = discover_test_cases(
        cases_dir,
        filter_pattern=args.filter,
        selection=selection,
    )
    if not cases:
        print("No matching test cases found.")
        return 0

    reporter = Reporter(
        use_color=not args.no_color,
        verbose=args.verbose,
        dump=args.dump,
        unit=args.unit,
    )
    mode_runs: list[tuple[str, list[TestRunResult], float]] = []
    for idx, (mode_name, worker_bin) in enumerate(targets):
        if len(targets) > 1:
            if idx > 0:
                print()
            reporter.print_mode_header(mode_name)
        if idx > 0 and args.update:
            cases = discover_test_cases(
                cases_dir,
                filter_pattern=args.filter,
                selection=selection,
            )
        results, wall_ms = _run_suite(
            cases,
            worker_bin,
            project_root,
            args,
            update=(args.update and idx == 0),
        )
        reporter.report_all(results, wall_ms, mode=mode_name)
        mode_runs.append((mode_name, results, wall_ms))
        if args.fail_fast and any(r.status not in ("PASS", "UPDATED") for r in results):
            break

    if len(mode_runs) > 1:
        print()
        reporter.print_combined_summary(mode_runs)

    if args.save:
        if len(mode_runs) == 1:
            m, results, wall_ms = mode_runs[0]
            save_json_report(Path(args.save), results, wall_ms, mode=m)
        else:
            save_multi_mode_json_report(Path(args.save), mode_runs)

    has_failures = any(
        r.status not in ("PASS", "UPDATED")
        for _, results, _ in mode_runs
        for r in results
    )
    return 1 if has_failures else 0

if __name__ == "__main__":
    raise SystemExit(main())
