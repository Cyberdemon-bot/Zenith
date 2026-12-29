from __future__ import annotations

import re
import struct
from dataclasses import dataclass, field
from pathlib import Path

from .config import TestSelection


INPUT_SOURCE_MARKER = "// === INPUT: SOURCE ==="
INPUT_ASM_MARKER = "// === INPUT: ASM ==="

EXPECTED_ERRORS_MARKER = "// === EXPECTED ERRORS ==="
EXPECTED_AST_MARKER = "// === EXPECTED AST ==="
EXPECTED_TYPES_MARKER = "// === EXPECTED TYPES ==="
EXPECTED_VM_MARKER = "// === EXPECTED VM ==="
EXPECTED_DISASM_MARKER = "// === EXPECTED DISASM ==="

_ALL_EXPECTED_MARKERS = (
    EXPECTED_ERRORS_MARKER,
    EXPECTED_AST_MARKER,
    EXPECTED_TYPES_MARKER,
    EXPECTED_VM_MARKER,
    EXPECTED_DISASM_MARKER,
)


@dataclass
class ErrorInfo:
    line: int
    col: int
    message: str = ""


@dataclass
class RegisterExpectation:
    reg_index: int
    expected_str: str
    reg_type: str  # I32, U32, F32, I64, U64, F64, BOOL, or ""


@dataclass
class TestCase:
    name: str
    path: Path
    kind: str = "source"  # "source" or "asm"
    input_source: str = ""
    load_error: str = ""

    has_ast: bool = False
    expected_ast: str = ""

    has_types: bool = False
    expected_types: str = ""

    has_errors: bool = False
    expected_errors: list[ErrorInfo] = field(default_factory=list)

    has_vm: bool = False
    expected_vm: str = ""

    has_disasm: bool = False
    expected_disasm: str = ""


def normalize_newlines(text: str) -> str:
    return text.replace("\r\n", "\n").replace("\r", "\n")


def _tokenize_sexpr(s: str) -> list[tuple[str, str]]:
    tokens: list[tuple[str, str]] = []
    n = len(s)
    i = 0
    while i < n:
        ch = s[i]
        if ch.isspace():
            i += 1
            continue
        if ch == "(":
            tokens.append(("LPAREN", "("))
            i += 1
            continue
        if ch == ")":
            tokens.append(("RPAREN", ")"))
            i += 1
            continue
        if ch == '"':
            start = i
            i += 1
            while i < n:
                if s[i] == "\\" and i + 1 < n:
                    i += 2
                elif s[i] == '"':
                    i += 1
                    break
                else:
                    i += 1
            tokens.append(("ATOM", s[start:i]))
            continue

        start = i
        while i < n and not s[i].isspace() and s[i] not in "()":
            i += 1
        word = s[start:i]
        tokens.append(("ATOM", word))

        # An unquoted attribute key (e.g. ':type') may be followed by a parenthesized
        # value such as '(i64, (bool, f64))'; capture that balanced group as one ATOM.
        if word.startswith(":"):
            j = i
            while j < n and s[j].isspace():
                j += 1
            if j < n and s[j] == "(":
                val_start = j
                depth = 0
                while j < n:
                    c = s[j]
                    if c == '"':
                        j += 1
                        while j < n:
                            if s[j] == "\\" and j + 1 < n:
                                j += 2
                            elif s[j] == '"':
                                j += 1
                                break
                            else:
                                j += 1
                        continue
                    if c == "(":
                        depth += 1
                    elif c == ")":
                        depth -= 1
                        if depth == 0:
                            j += 1
                            break
                    j += 1
                tokens.append(("ATOM", s[val_start:j]))
                i = j
    return tokens


def format_sexpr(raw: str) -> str:
    s = raw.strip()
    if not s.startswith("("):
        return s

    tokens = _tokenize_sexpr(s)
    lines: list[str] = []

    def emit_node(pos: int, depth: int) -> int:
        if pos >= len(tokens) or tokens[pos][0] != "LPAREN":
            return pos
        pos += 1
        atoms: list[str] = []
        while pos < len(tokens) and tokens[pos][0] == "ATOM":
            atoms.append(tokens[pos][1])
            pos += 1

        pad = "  " * depth
        header = " ".join(atoms)
        if pos < len(tokens) and tokens[pos][0] == "RPAREN":
            lines.append(f"{pad}({header})")
            return pos + 1

        lines.append(f"{pad}({header}")
        while pos < len(tokens) and tokens[pos][0] == "LPAREN":
            pos = emit_node(pos, depth + 1)
        if pos < len(tokens) and tokens[pos][0] == "RPAREN":
            pos += 1
        lines.append(f"{pad})")
        return pos

    pos = 0
    while pos < len(tokens):
        if tokens[pos][0] == "LPAREN":
            pos = emit_node(pos, 0)
        else:
            pos += 1
    return "\n".join(lines)


def format_error(err: ErrorInfo) -> str:
    base = f"{err.line}:{err.col}"
    return f"{base} {err.message}" if err.message else base


def render_errors(errors: list[ErrorInfo]) -> str:
    return "\n".join(format_error(e) for e in errors).strip()


def render_expected_errors(expected: list[ErrorInfo], actual: list[ErrorInfo]) -> str:
    lines: list[str] = []
    for idx, exp in enumerate(expected):
        msg = exp.message
        if not msg and idx < len(actual) and actual[idx].line == exp.line and actual[idx].col == exp.col:
            msg = actual[idx].message
        lines.append(format_error(ErrorInfo(exp.line, exp.col, msg)))
    return "\n".join(lines).strip()


_ERROR_LINE_RE = re.compile(r"^(\d+):(\d+)(?:\s+(.*))?$")


def parse_error_line(line: str) -> ErrorInfo | None:
    m = _ERROR_LINE_RE.match(line.strip())
    if not m:
        return None
    return ErrorInfo(int(m.group(1)), int(m.group(2)), (m.group(3) or "").strip())


_INPUT_HEADER_RE = re.compile(
    r"^(?:[ \t]*\n)*(// === INPUT: (?:SOURCE|ASM) ===)[ \t]*\n?",
)
_EXPECTED_MARKER_RE = re.compile(
    r"^(" + "|".join(re.escape(m) for m in _ALL_EXPECTED_MARKERS) + r")[ \t]*$",
    re.MULTILINE,
)


def load_test_case(path: Path, root: Path) -> TestCase:
    rel = path.relative_to(root).with_suffix("")
    tc = TestCase(name=rel.as_posix(), path=path)

    try:
        content = normalize_newlines(path.read_text(encoding="utf-8"))
    except (OSError, UnicodeDecodeError) as exc:
        tc.load_error = f"Failed to read {path}: {exc}"
        return tc

    header_match = _INPUT_HEADER_RE.match(content)
    if header_match:
        header_tag = header_match.group(1)
        tc.kind = "asm" if header_tag == INPUT_ASM_MARKER else "source"
        source_offset = header_match.end()
    else:
        tc.kind = "source"
        source_offset = 0

    matches = list(_EXPECTED_MARKER_RE.finditer(content, source_offset))
    seen_tags: set[str] = set()
    for m in matches:
        tag = m.group(1)
        if tag in seen_tags:
            tc.load_error = f"Duplicate section marker: {tag}"
            return tc
        seen_tags.add(tag)

    input_end = matches[0].start() if matches else len(content)
    raw_input = content[source_offset:input_end]
    if not header_match and raw_input.startswith("\n"):
        raw_input = raw_input[1:]
    tc.input_source = raw_input

    for idx, m in enumerate(matches):
        tag = m.group(1)
        begin = m.end()
        end = matches[idx + 1].start() if idx + 1 < len(matches) else len(content)
        body = content[begin:end]

        if tag == EXPECTED_AST_MARKER:
            tc.has_ast = True
            tc.expected_ast = body.strip()
        elif tag == EXPECTED_TYPES_MARKER:
            tc.has_types = True
            tc.expected_types = body.strip()
        elif tag == EXPECTED_VM_MARKER:
            tc.has_vm = True
            tc.expected_vm = body.strip()
            _, vm_err = parse_vm_expectations_strict(tc.expected_vm)
            if vm_err and not tc.load_error:
                tc.load_error = vm_err
        elif tag == EXPECTED_DISASM_MARKER:
            tc.has_disasm = True
            tc.expected_disasm = body.strip()
        elif tag == EXPECTED_ERRORS_MARKER:
            tc.has_errors = True
            for raw_line in body.split("\n"):
                line = raw_line.strip()
                if not line or line.startswith("//"):
                    continue
                parsed = parse_error_line(line)
                if parsed is None:
                    tc.load_error = (
                        f"Invalid error expectation '{line}' (expected 'LINE:COL [message]')"
                    )
                    break
                tc.expected_errors.append(parsed)

    return tc


def list_test_paths(root_dir: Path) -> list[tuple[str, Path]]:
    paths = sorted(p for p in root_dir.rglob("*.test") if p.is_file())
    return [
        (path.relative_to(root_dir).with_suffix("").as_posix(), path)
        for path in paths
    ]


def discover_test_cases(
    root_dir: Path,
    filter_pattern: str | None = None,
    selection: TestSelection | None = None,
) -> list[TestCase]:
    cases: list[TestCase] = []
    regex: re.Pattern[str] | None = None
    if filter_pattern:
        try:
            regex = re.compile(filter_pattern)
        except re.error:
            regex = None

    for name, path in list_test_paths(root_dir):
        if selection is not None and not selection.selects(name):
            continue
        if filter_pattern:
            if regex is not None:
                if not regex.search(name):
                    continue
            elif filter_pattern not in name:
                continue
        cases.append(load_test_case(path, root_dir))
    return cases


_VALID_REG_TYPES: frozenset[str] = frozenset(
    {"", "I32", "U32", "F32", "I64", "U64", "F64", "BOOL"}
)
_VM_REG_LINE_RE = re.compile(r"^[Rr](\d+)\s*=(?!=)\s*(.+)$")


def parse_vm_expectations_strict(expected_block: str) -> tuple[list[RegisterExpectation], str]:
    expects: list[RegisterExpectation] = []
    for raw_line in expected_block.split("\n"):
        line = raw_line.strip()
        if not line or line.startswith("//") or line.startswith(";"):
            continue
        if line.startswith("TRAP:"):
            continue

        m = _VM_REG_LINE_RE.match(line)
        if not m:
            return (
                [],
                f"Invalid VM expectation '{line}' (expected 'R<n> = <val> [(TYPE)]' or 'TRAP: ...')",
            )

        reg_idx = int(m.group(1))
        if reg_idx < 0 or reg_idx > 255:
            return (
                [],
                f"Invalid VM expectation '{line}' (register index {reg_idx} out of range 0..255)",
            )

        right = m.group(2).strip()
        reg_type = ""
        open_p = right.find("(")
        if open_p != -1:
            close_p = right.find(")", open_p)
            if close_p == -1 or close_p != len(right) - 1:
                return (
                    [],
                    f"Invalid VM expectation '{line}' (expected 'R<n> = <val> [(TYPE)]' or 'TRAP: ...')",
                )
            reg_type = right[open_p + 1 : close_p].strip()
            right = right[:open_p].strip()

        if not right or reg_type not in _VALID_REG_TYPES:
            return (
                [],
                f"Invalid VM expectation '{line}' (expected 'R<n> = <val> [(TYPE)]' or 'TRAP: ...')",
            )

        expects.append(RegisterExpectation(reg_idx, right, reg_type))
    return expects, ""


def parse_vm_expectations(expected_block: str) -> list[RegisterExpectation]:
    expects, _ = parse_vm_expectations_strict(expected_block)
    return expects


_U64 = struct.Struct("<Q")
_I64 = struct.Struct("<q")
_I32 = struct.Struct("<i")
_U32 = struct.Struct("<I")
_F32 = struct.Struct("<f")
_F64 = struct.Struct("<d")


def _format_float_cpp(val: float) -> str:
    return f"{val:.6g}"


def _decode_u64(u64: int, reg_type: str, expected_str: str) -> str:
    if reg_type == "U64":
        return f"{u64} (U64)"
    if reg_type == "BOOL":
        return f"{'true' if u64 != 0 else 'false'} (BOOL)"

    raw8 = _U64.pack(u64 & 0xFFFFFFFFFFFFFFFF)
    raw4 = raw8[:4]

    if reg_type == "I32":
        return f"{_I32.unpack(raw4)[0]} (I32)"
    if reg_type == "U32":
        return f"{_U32.unpack(raw4)[0]} (U32)"
    if reg_type == "F32":
        return f"{_format_float_cpp(_F32.unpack(raw4)[0])} (F32)"
    if reg_type == "I64":
        return f"{_I64.unpack(raw8)[0]} (I64)"
    if reg_type == "F64":
        return f"{_format_float_cpp(_F64.unpack(raw8)[0])} (F64)"

    if "." in expected_str:
        return _format_float_cpp(_F32.unpack(raw4)[0])
    return str(_I64.unpack(raw8)[0])


def format_vm_result(trapped: bool, trap_msg: str, regs: list[int], expected_vm: str) -> str:
    if trapped:
        return trap_msg.strip()

    expects = parse_vm_expectations(expected_vm)
    lines: list[str] = []
    if expects:
        for exp in expects:
            if exp.reg_index >= len(regs):
                lines.append(f"R{exp.reg_index} = <out of bounds (max regs: {len(regs)})>")
            else:
                lines.append(
                    f"R{exp.reg_index} = {_decode_u64(regs[exp.reg_index], exp.reg_type, exp.expected_str)}"
                )
    else:
        for idx, val in enumerate(regs):
            if val != 0 or idx == 0:
                lines.append(f"R{idx} = {_decode_u64(val, 'I32', '')}")

    return "\n".join(lines).strip()


def build_updated_content(
    tc: TestCase,
    outputs: dict[str, str],
    actual_errors: list[ErrorInfo],
) -> str:
    parts: list[str] = []
    header = INPUT_ASM_MARKER if tc.kind == "asm" else INPUT_SOURCE_MARKER
    parts.append(header + "\n")
    parts.append(tc.input_source)
    if not tc.input_source.endswith("\n"):
        parts.append("\n")

    if actual_errors:
        parts.append(f"{EXPECTED_ERRORS_MARKER}\n{render_errors(actual_errors)}\n\n")

    for marker in (
        EXPECTED_AST_MARKER,
        EXPECTED_TYPES_MARKER,
        EXPECTED_VM_MARKER,
        EXPECTED_DISASM_MARKER,
    ):
        if marker in outputs:
            parts.append(f"{marker}\n{outputs[marker]}\n\n")

    return "".join(parts).rstrip("\r\n") + "\n"
