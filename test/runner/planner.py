from __future__ import annotations

from collections import deque
from dataclasses import dataclass, field
from typing import Any

from .testcase import (
    EXPECTED_AST_MARKER,
    EXPECTED_DISASM_MARKER,
    EXPECTED_TYPES_MARKER,
    EXPECTED_VM_MARKER,
    ErrorInfo,
    TestCase,
    build_updated_content,
    format_sexpr,
    format_vm_result,
    normalize_newlines,
    render_errors,
    render_expected_errors,
)
from .worker import WorkerClient, WorkerCrashError, WorkerTimeoutError


_PIPELINE_EDGES: tuple[tuple[str, str, str], ...] = (
    ("SOURCE", "AST", "Parse"),
    ("AST", "TYPES", "TypeCheck"),
    ("TYPES", "LOWERED", "Lower"),
    ("LOWERED", "MODULE", "CodeGen"),
    ("ASM", "MODULE", "Assemble"),
    ("MODULE", "VM", "Execute"),
)

_STAGE_DISPLAY_NAMES: dict[str, str] = {
    "Parse": "Parse",
    "TypeCheck": "Check",
    "Lower": "Lower",
    "CodeGen": "CodeGen",
    "Assemble": "Asm",
    "Execute": "Exec",
}


@dataclass
class Mismatch:
    section: str
    expected: str
    actual: str


@dataclass
class TestRunResult:
    name: str
    status: str  # "PASS", "FAIL", "UPDATED", "TIMEOUT", "CRASH", "ERROR"
    timings_us: list[tuple[str, int]] = field(default_factory=list)
    outputs: dict[str, str] = field(default_factory=dict)
    errors: list[ErrorInfo] = field(default_factory=list)
    mismatches: list[Mismatch] = field(default_factory=list)
    fatal_error: str = ""
    last_cmd: str = ""
    crash_signal: str = ""
    stderr: str = ""

    @property
    def total_cpp_us(self) -> int:
        return sum(us for _, us in self.timings_us)


def _find_path(start: str, goal: str) -> list[str] | None:
    if start == goal:
        return []
    visited = {start}
    parent: dict[str, tuple[str, str]] = {}
    q: deque[str] = deque([start])

    while q:
        cur = q.popleft()
        if cur == goal:
            path: list[str] = []
            node = goal
            while node != start:
                prev_node, stage = parent[node]
                path.append(stage)
                node = prev_node
            path.reverse()
            return path

        for src, dst, stage in _PIPELINE_EDGES:
            if src == cur and dst not in visited:
                visited.add(dst)
                parent[dst] = (cur, stage)
                q.append(dst)
    return None


def plan_stages(tc: TestCase) -> tuple[list[str], str]:
    start = "ASM" if tc.kind == "asm" else "SOURCE"
    targets: list[str] = []
    if tc.has_ast:
        targets.append("AST")
    if tc.has_types:
        targets.append("TYPES")
    if tc.has_disasm:
        targets.append("MODULE")
    if tc.has_vm:
        targets.append("VM")

    if not targets:
        if tc.has_errors:
            path = _find_path(start, "MODULE")
            if path is None:
                return [], "No compile path available for error expectation"
            return path, ""
        default_target = "VM" if start == "ASM" else "AST"
        path = _find_path(start, default_target)
        return (path or []), ""

    longest: list[str] = []
    for target in targets:
        path = _find_path(start, target)
        if path is None:
            return [], f"Incompatible expectation: cannot reach {target} from input {start}"
        if len(path) > len(longest):
            longest = path
    return longest, ""


def run_test_case(
    worker: WorkerClient,
    tc: TestCase,
    timeout_ms: int = 2000,
    update: bool = False,
    dump: bool = False,
) -> TestRunResult:
    res = TestRunResult(name=tc.name, status="PASS")

    if tc.load_error:
        res.status = "ERROR"
        res.fatal_error = tc.load_error
        return res

    if not tc.input_source.strip():
        res.status = "ERROR"
        res.fatal_error = "No input source before expected markers"
        return res

    has_any_expectation = (
        tc.has_ast or tc.has_types or tc.has_errors or tc.has_vm or tc.has_disasm
    )
    if not has_any_expectation and not update:
        res.status = "ERROR"
        res.fatal_error = "No expectations found; add expected section or run with --update"
        return res

    stages, plan_err = plan_stages(tc)
    if plan_err:
        res.status = "ERROR"
        res.fatal_error = plan_err
        return res

    actual_errors: list[ErrorInfo] = []
    update_markers: set[str] = set()
    default_update = update and not has_any_expectation
    want_ast_update = tc.has_ast or (default_update and tc.kind == "source")
    want_types_update = tc.has_types
    want_disasm_update = tc.has_disasm
    want_vm_update = tc.has_vm or (default_update and tc.kind == "asm")

    def send_cmd(cmd: str, payload: bytes = b"") -> dict[str, Any]:
        res.last_cmd = cmd
        return worker.send(cmd, payload=payload, timeout_ms=timeout_ms)

    worker.drain_stderr()

    try:
        res.last_cmd = "BEGIN"
        reply = worker.ensure_session(timeout_ms=timeout_ms)
        if not reply.get("ok"):
            res.status = "ERROR"
            res.fatal_error = str(reply.get("fatal", "BEGIN failed"))
            return res

        payload = tc.input_source.encode("utf-8")
        reply = send_cmd(f"LOAD {tc.kind} {len(payload)}", payload=payload)
        if not reply.get("ok"):
            res.status = "ERROR"
            res.fatal_error = str(reply.get("fatal", "LOAD failed"))
            return res

        for stage in stages:
            reply = send_cmd(f"STAGE {stage}")
            if not reply.get("ok"):
                res.status = "ERROR"
                res.fatal_error = str(reply.get("fatal", f"STAGE {stage} failed"))
                break

            res.timings_us.append((_STAGE_DISPLAY_NAMES.get(stage, stage), int(reply.get("us", 0))))
            stage_errors = [
                ErrorInfo(int(e["line"]), int(e["col"]), str(e["msg"]))
                for e in reply.get("errors", [])
            ]

            if stage == "Parse" and (want_ast_update or dump):
                insp = send_cmd("INSPECT ast")
                if not insp.get("ok"):
                    res.status = "ERROR"
                    res.fatal_error = str(insp.get("fatal", "INSPECT ast failed"))
                    break
                res.outputs[EXPECTED_AST_MARKER] = format_sexpr(str(insp.get("data", "")))
                res.timings_us.append(("Dump", int(insp.get("us", 0))))
                if want_ast_update:
                    update_markers.add(EXPECTED_AST_MARKER)

            if stage == "TypeCheck" and (want_types_update or dump):
                insp = send_cmd("INSPECT types")
                if not insp.get("ok"):
                    res.status = "ERROR"
                    res.fatal_error = str(insp.get("fatal", "INSPECT types failed"))
                    break
                res.outputs[EXPECTED_TYPES_MARKER] = format_sexpr(str(insp.get("data", "")))
                res.timings_us.append(("Dump", int(insp.get("us", 0))))
                if want_types_update:
                    update_markers.add(EXPECTED_TYPES_MARKER)

            if stage_errors:
                actual_errors = stage_errors
                break

            if stage in ("CodeGen", "Assemble") and (want_disasm_update or dump):
                insp = send_cmd("INSPECT disasm")
                if not insp.get("ok"):
                    res.status = "ERROR"
                    res.fatal_error = str(insp.get("fatal", "INSPECT disasm failed"))
                    break
                res.outputs[EXPECTED_DISASM_MARKER] = str(insp.get("data", ""))
                res.timings_us.append(("Disasm", int(insp.get("us", 0))))
                if want_disasm_update:
                    update_markers.add(EXPECTED_DISASM_MARKER)

            if stage == "Execute":
                insp = send_cmd("INSPECT vm")
                if not insp.get("ok"):
                    res.status = "ERROR"
                    res.fatal_error = str(insp.get("fatal", "INSPECT vm failed"))
                    break
                res.outputs[EXPECTED_VM_MARKER] = format_vm_result(
                    bool(insp.get("trapped", False)),
                    str(insp.get("trap", "")),
                    [int(x) for x in insp.get("regs", [])],
                    tc.expected_vm,
                )
                if want_vm_update:
                    update_markers.add(EXPECTED_VM_MARKER)

    except WorkerTimeoutError as exc:
        res.status = "TIMEOUT"
        res.last_cmd = exc.cmd
        res.stderr = exc.stderr
        return res
    except WorkerCrashError as exc:
        res.status = "CRASH"
        res.last_cmd = exc.cmd
        res.crash_signal = exc.signal_name
        res.stderr = exc.stderr
        return res

    res.errors = actual_errors

    if res.status == "ERROR":
        return res

    if update:
        outputs_to_write = {k: v for k, v in res.outputs.items() if k in update_markers}
        if not outputs_to_write and not actual_errors:
            res.status = "ERROR"
            res.fatal_error = "Cannot update test: no expected outputs or errors were produced"
            return res
        new_content = build_updated_content(tc, outputs_to_write, actual_errors)
        old_content = normalize_newlines(tc.path.read_text(encoding="utf-8"))
        if new_content != old_content:
            tc.path.write_bytes(new_content.encode("utf-8"))
            res.status = "UPDATED"
        else:
            res.status = "PASS"
        return res

    # Compare expected vs actual
    if tc.has_errors or actual_errors:
        exp_err_str = render_expected_errors(tc.expected_errors, actual_errors)
        act_err_str = render_errors(actual_errors)
        if exp_err_str != act_err_str:
            res.mismatches.append(Mismatch("Errors", exp_err_str, act_err_str))

    checks = (
        (tc.has_ast, "AST", tc.expected_ast, EXPECTED_AST_MARKER),
        (tc.has_types, "Types", tc.expected_types, EXPECTED_TYPES_MARKER),
        (tc.has_vm, "VM", tc.expected_vm, EXPECTED_VM_MARKER),
        (tc.has_disasm, "Disasm", tc.expected_disasm, EXPECTED_DISASM_MARKER),
    )
    for enabled, label, expected_val, marker in checks:
        if not enabled:
            continue
        actual_val = res.outputs.get(marker, "")
        if expected_val != actual_val:
            res.mismatches.append(Mismatch(label, expected_val, actual_val))

    if res.mismatches:
        res.status = "FAIL"
    return res
