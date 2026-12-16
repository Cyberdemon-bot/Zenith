from __future__ import annotations

import contextlib
import io
import sys
import tempfile
import unittest
from pathlib import Path
from typing import Any

from test.runner.__main__ import parse_args
from test.runner.planner import plan_stages, run_test_case
from test.runner.testcase import (
    EXPECTED_AST_MARKER,
    EXPECTED_DISASM_MARKER,
    EXPECTED_ERRORS_MARKER,
    EXPECTED_VM_MARKER,
    ErrorInfo,
    TestCase,
    build_updated_content,
    format_sexpr,
    format_vm_result,
    load_test_case,
)
from test.runner.worker import WorkerClient, WorkerCrashError


class _FakeWorker:
    def __init__(self, responses: dict[str, dict[str, Any]]) -> None:
        self.responses = responses
        self.commands: list[str] = []

    def drain_stderr(self) -> str:
        return ""

    def ensure_session(self, timeout_ms: int = 2000) -> dict[str, Any]:
        self.commands.append("BEGIN")
        return {"ok": True}

    def send(self, command_line: str, payload: bytes = b"", timeout_ms: int = 2000) -> dict[str, Any]:
        self.commands.append(command_line)
        key = command_line.split(" ", 1)[0] if command_line.startswith("LOAD ") else command_line
        return self.responses[key]


class TestCaseParsingTests(unittest.TestCase):
    def _write_case(self, tmpdir: str, rel_path: str, body: str) -> tuple[Path, Path]:
        root = Path(tmpdir)
        path = root / rel_path
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(body.encode("utf-8"))
        return root, path

    def test_source_and_asm_load(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root, src_path = self._write_case(
                tmp,
                "tc_ok.test",
                "// === INPUT: SOURCE ===\nlet x = 1;\n// === EXPECTED AST ===\nProgram\n",
            )
            tc = load_test_case(src_path, root)
            self.assertEqual(tc.load_error, "")
            self.assertEqual(tc.kind, "source")
            self.assertTrue(tc.has_ast)
            self.assertEqual(tc.expected_ast, "Program")

            _, asm_path = self._write_case(
                tmp,
                "vm_ok.test",
                "// === INPUT: ASM ===\nRet 0, 0\n// === EXPECTED VM ===\nR0 = 42 (I32)\n// comment\n",
            )
            tc_asm = load_test_case(asm_path, root)
            self.assertEqual(tc_asm.load_error, "")
            self.assertEqual(tc_asm.kind, "asm")
            self.assertTrue(tc_asm.has_vm)

    def test_trap_expectation_valid(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root, path = self._write_case(
                tmp,
                "vm_trap.test",
                "// === INPUT: ASM ===\nRet 0, 0\n// === EXPECTED VM ===\nTRAP: Division by zero\n",
            )
            tc = load_test_case(path, root)
            self.assertEqual(tc.load_error, "")
            self.assertTrue(tc.has_vm)

    def test_duplicate_marker_and_invalid_error_line(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root, dup_path = self._write_case(
                tmp,
                "dup.test",
                "// === INPUT: SOURCE ===\nlet x = 1;\n"
                "// === EXPECTED AST ===\na\n// === EXPECTED AST ===\nb\n",
            )
            self.assertIn("Duplicate section marker", load_test_case(dup_path, root).load_error)

            _, err_path = self._write_case(
                tmp,
                "bad_err.test",
                "// === INPUT: SOURCE ===\nlet x = 1;\n// === EXPECTED ERRORS ===\nnot a line:col\n",
            )
            self.assertIn("Invalid error expectation", load_test_case(err_path, root).load_error)

    def test_invalid_vm_expectations_rejected(self) -> None:
        bad_blocks = [
            "R0 == 5 (I32)",
            "R999 = 1 (I32)",
            "R0 = 1 (BADTYPE)",
            "X0 = 1 (I32)",
            "R0 = ",
        ]
        with tempfile.TemporaryDirectory() as tmp:
            for idx, vm_block in enumerate(bad_blocks):
                root, path = self._write_case(
                    tmp,
                    f"bad_vm_{idx}.test",
                    f"// === INPUT: ASM ===\nRet 0, 0\n// === EXPECTED VM ===\n{vm_block}\n",
                )
                tc = load_test_case(path, root)
                self.assertIn("Invalid VM expectation", tc.load_error, vm_block)

    def test_format_vm_and_build_updated_content(self) -> None:
        out = format_vm_result(False, "", [0xFFFFFFFF, 7], "R0 = -1 (I32)\nR1 = 7 (I64)")
        self.assertEqual(out, "R0 = -1 (I32)\nR1 = 7 (I64)")
        tc = TestCase(name="sample", path=Path("sample.test"), kind="source", input_source="let x = 1;")
        rendered = build_updated_content(
            tc,
            {EXPECTED_AST_MARKER: "AstBody"},
            [ErrorInfo(1, 2, "bad")],
        )
        self.assertIn("// === INPUT: SOURCE ===", rendered)
        self.assertIn(EXPECTED_ERRORS_MARKER, rendered)
        self.assertIn(EXPECTED_AST_MARKER, rendered)


class PlannerTests(unittest.TestCase):
    def test_plan_stages(self) -> None:
        tc_ast = TestCase(name="a", path=Path("a.test"), kind="source", has_ast=True)
        self.assertEqual(plan_stages(tc_ast), (["Parse"], ""))

        tc_vm = TestCase(name="b", path=Path("b.test"), kind="source", has_vm=True)
        self.assertEqual(
            plan_stages(tc_vm),
            (["Parse", "TypeCheck", "Lower", "CodeGen", "Execute"], ""),
        )

        tc_bad = TestCase(name="c", path=Path("c.test"), kind="asm", has_ast=True)
        stages, err = plan_stages(tc_bad)
        self.assertEqual(stages, [])
        self.assertIn("Incompatible expectation", err)

    def test_update_error_only_does_not_inject_ast_or_types(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "tc_err.test"
            path.write_text(
                "// === INPUT: SOURCE ===\nbad code\n// === EXPECTED ERRORS ===\n1:1 old\n",
                encoding="utf-8",
            )
            tc = load_test_case(path, Path(tmp))
            worker = _FakeWorker(
                {
                    "LOAD": {"ok": True},
                    "STAGE Parse": {"ok": True, "us": 10, "errors": []},
                    "STAGE TypeCheck": {
                        "ok": True,
                        "us": 15,
                        "errors": [{"line": 1, "col": 1, "msg": "new err"}],
                    },
                }
            )
            res = run_test_case(worker, tc, update=True)  # type: ignore[arg-type]
            self.assertEqual(res.status, "UPDATED")
            content = path.read_text(encoding="utf-8")
            self.assertIn("1:1 new err", content)
            self.assertNotIn(EXPECTED_AST_MARKER, content)
            self.assertNotIn("// === EXPECTED TYPES ===", content)

    def test_update_error_only_producing_zero_errors_is_error(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            original = "// === INPUT: SOURCE ===\nlet x = 1;\n// === EXPECTED ERRORS ===\n1:1 old\n"
            path = Path(tmp) / "tc_err.test"
            path.write_text(original, encoding="utf-8")
            tc = load_test_case(path, Path(tmp))
            worker = _FakeWorker(
                {
                    "LOAD": {"ok": True},
                    "STAGE Parse": {"ok": True, "us": 10, "errors": []},
                    "STAGE TypeCheck": {"ok": True, "us": 10, "errors": []},
                    "STAGE Lower": {"ok": True, "us": 5, "errors": []},
                    "STAGE CodeGen": {"ok": True, "us": 5, "errors": []},
                }
            )
            res = run_test_case(worker, tc, update=True)  # type: ignore[arg-type]
            self.assertEqual(res.status, "ERROR")
            self.assertEqual(path.read_text(encoding="utf-8"), original)

    def test_update_brand_new_source_populates_ast_only(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "new.test"
            path.write_text("// === INPUT: SOURCE ===\nlet x = 1;\n", encoding="utf-8")
            tc = load_test_case(path, Path(tmp))
            worker = _FakeWorker(
                {
                    "LOAD": {"ok": True},
                    "STAGE Parse": {"ok": True, "us": 10, "errors": []},
                    "INSPECT ast": {"ok": True, "us": 2, "data": "ProgramNode"},
                }
            )
            res = run_test_case(worker, tc, update=True)  # type: ignore[arg-type]
            self.assertEqual(res.status, "UPDATED")
            content = path.read_text(encoding="utf-8")
            self.assertIn(EXPECTED_AST_MARKER, content)
            self.assertIn("ProgramNode", content)

    def test_update_disasm_and_vm_preserves_selected_sections(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "asm_both.test"
            path.write_text(
                "// === INPUT: ASM ===\nRet 0, 0\n"
                "// === EXPECTED DISASM ===\nold\n"
                "// === EXPECTED VM ===\nR0 = 1 (I32)\n",
                encoding="utf-8",
            )
            tc = load_test_case(path, Path(tmp))
            worker = _FakeWorker(
                {
                    "LOAD": {"ok": True},
                    "STAGE Assemble": {"ok": True, "us": 5, "errors": []},
                    "INSPECT disasm": {"ok": True, "us": 2, "data": "new disasm"},
                    "STAGE Execute": {"ok": True, "us": 4, "errors": []},
                    "INSPECT vm": {"ok": True, "trapped": False, "trap": "", "regs": [42]},
                }
            )
            res = run_test_case(worker, tc, update=True)  # type: ignore[arg-type]
            self.assertEqual(res.status, "UPDATED")
            content = path.read_text(encoding="utf-8")
            self.assertIn(EXPECTED_DISASM_MARKER + "\nnew disasm", content)
            self.assertIn(EXPECTED_VM_MARKER + "\nR0 = 42 (I32)", content)


class WorkerClientTests(unittest.TestCase):
    def _spawn_script_worker(self, tmpdir: str, script_body: str) -> tuple[WorkerClient, Path]:
        script = Path(tmpdir) / "fake_worker.py"
        script.write_text(script_body, encoding="utf-8")
        # Wrap WorkerClient._start command via a tiny executable shim invoking python3
        shim = Path(tmpdir) / "fake_worker.sh"
        shim.write_text(f"#!/bin/sh\nexec \"{sys.executable}\" \"{script}\"\n", encoding="utf-8")
        shim.chmod(0o755)
        return WorkerClient(shim), shim

    def test_ensure_session_restarts_dead_worker(self) -> None:
        script = (
            "import json, sys\n"
            "for line in sys.stdin:\n"
            "    cmd = line.strip()\n"
            "    if cmd == 'BEGIN':\n"
            "        print(json.dumps({'ok': True}), flush=True)\n"
            "    elif cmd == 'EXIT_NOW':\n"
            "        sys.exit(0)\n"
            "    elif cmd == 'QUIT':\n"
            "        break\n"
        )
        with tempfile.TemporaryDirectory() as tmp:
            client, _ = self._spawn_script_worker(tmp, script)
            try:
                self.assertEqual(client.ensure_session(), {"ok": True})
                client.send("BEGIN")
                # Force worker to exit cleanly while client thinks session is open
                assert client._proc is not None
                client._proc.stdin.write(b"EXIT_NOW\n")  # type: ignore[union-attr]
                client._proc.stdin.flush()  # type: ignore[union-attr]
                client._proc.wait(timeout=2.0)
                # ensure_session must notice dead proc and reopen a fresh session
                self.assertEqual(client.ensure_session(), {"ok": True})
            finally:
                client.close()

    def test_malformed_json_reports_protocol_error(self) -> None:
        script = (
            "import sys\n"
            "for line in sys.stdin:\n"
            "    print('not-json', flush=True)\n"
        )
        with tempfile.TemporaryDirectory() as tmp:
            client, _ = self._spawn_script_worker(tmp, script)
            try:
                with self.assertRaises(WorkerCrashError) as ctx:
                    client.send("BEGIN")
                self.assertEqual(ctx.exception.signal_name, "protocol error")
                self.assertIsNone(ctx.exception.returncode)
            finally:
                client.close()


class CliArgsTests(unittest.TestCase):
    def test_default_dir_is_none(self) -> None:
        args = parse_args(["--no-ui"])
        self.assertIsNone(args.dir)

    def test_mode_flag_rejected(self) -> None:
        with contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit) as ctx:
                parse_args(["--no-ui", "--mode", "debug"])
        self.assertEqual(ctx.exception.code, 2)

    def test_cli_only_flags_require_no_ui(self) -> None:
        with contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit) as ctx:
                parse_args(["--update"])
        self.assertEqual(ctx.exception.code, 2)


class SExprAndRoundTripTests(unittest.TestCase):
    def test_format_sexpr_preserves_tuple_type_attrs(self) -> None:
        compact = '(Program (FuncDecl :type (i64, (bool, f64)) (Identifier "f" :type (i64, (bool, f64)))))'
        expected = (
            "(Program\n"
            "  (FuncDecl :type (i64, (bool, f64))\n"
            '    (Identifier "f" :type (i64, (bool, f64)))\n'
            "  )\n"
            ")"
        )
        self.assertEqual(format_sexpr(compact), expected)
        self.assertEqual(format_sexpr("ProgramNode"), "ProgramNode")

    def test_disasm_assemble_bit_exact_round_trip(self) -> None:
        worker_path = Path("build/macosx/arm64/release/TestWorker")
        if not worker_path.exists():
            self.skipTest("Release TestWorker binary not built")

        src = (
            "func divmod(a: i64, b: i64) -> (i64, i64) {\n"
            "    return (a / b, a % b);\n"
            "}\n"
            "func main() -> i64 {\n"
            "    let (q, r) = divmod(47, 5);\n"
            "    let f = 3.5;\n"
            "    return q * 10 + r + (f as i64);\n"
            "}\n"
        )
        client = WorkerClient(worker_path)
        try:
            self.assertTrue(client.ensure_session()["ok"])
            payload = src.encode("utf-8")
            self.assertTrue(client.send(f"LOAD source {len(payload)}", payload=payload)["ok"])
            for st in ("Parse", "TypeCheck", "Lower", "CodeGen", "Execute"):
                rep = client.send(f"STAGE {st}")
                self.assertTrue(rep["ok"], rep)
                self.assertEqual(rep.get("errors", []), [])
            disasm1 = client.send("INSPECT disasm")["data"]
            vm1 = client.send("INSPECT vm")["regs"]

            # Assemble the disassembled canonical ASM back into a fresh module
            asm_bytes = disasm1.encode("utf-8")
            self.assertTrue(client.send(f"LOAD asm {len(asm_bytes)}", payload=asm_bytes)["ok"])
            rep = client.send("STAGE Assemble")
            self.assertTrue(rep["ok"], rep)
            disasm2 = client.send("INSPECT disasm")["data"]
            self.assertEqual(disasm1, disasm2)

            rep = client.send("STAGE Execute")
            self.assertTrue(rep["ok"], rep)
            vm2 = client.send("INSPECT vm")["regs"]
            self.assertEqual(vm1, vm2)

            # Negative Assembler hardening checks: .regs too small, empty proto, missing operands
            for bad_asm in (
                ".proto 0 entry\n.regs 1\nLoadImm R5, 1\nRet R5\n",
                ".proto 0 entry\n.params 0\n",
                ".proto 0 entry\nAdd.I64 R1\nRet R1\n",
            ):
                b = bad_asm.encode("utf-8")
                self.assertTrue(client.send(f"LOAD asm {len(b)}", payload=b)["ok"])
                bad_rep = client.send("STAGE Assemble")
                self.assertFalse(bad_rep["ok"], bad_asm)
        finally:
            client.close()


if __name__ == "__main__":
    unittest.main()
