#!/usr/bin/env python3
"""Human-readable pretty-printer for Zenith canonical machine dumps.

Supports:
  - ast:    formats compact 1-line S-expressions from Dumper::DumpAst into 2-space trees.
  - disasm: formats canonical Module ASM from Disassembler::Disassemble with PC indices,
            resolved jump target annotations, column alignment, and constant previews.
"""

from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from test.runner.testcase import format_sexpr  # noqa: E402

_U64 = struct.Struct("<Q")
_I32 = struct.Struct("<i")
_U32 = struct.Struct("<I")
_I64 = struct.Struct("<q")
_F32 = struct.Struct("<f")
_F64 = struct.Struct("<d")


def _format_const_preview(hex_token: str) -> str:
    raw = int(hex_token, 16)
    b8 = _U64.pack(raw & 0xFFFFFFFFFFFFFFFF)
    b4 = b8[:4]
    i32 = _I32.unpack(b4)[0]
    i64 = _I64.unpack(b8)[0]
    f32 = _F32.unpack(b4)[0]
    f64 = _F64.unpack(b8)[0]
    return f"0x{raw:016x}  (i32: {i32:>11} | i64: {i64:>12} | f32: {f32:>11.6g} | f64: {f64:.6g})"


def format_disasm(text: str) -> str:
    protos: list[dict[str, object]] = []
    cur: dict[str, object] | None = None

    for raw_line in text.splitlines():
        line = raw_line.strip()
        if not line or line.startswith(";") or line.startswith("//"):
            continue
        if line.startswith(".proto"):
            parts = line.split()
            pid = parts[1] if len(parts) > 1 and parts[1] != "entry" else str(len(protos))
            is_entry = "entry" in parts[1:]
            cur = {
                "id": pid,
                "entry": is_entry,
                "params": "0",
                "returns": "0",
                "regs": "0",
                "consts": [],
                "insts": [],
            }
            protos.append(cur)
            continue

        if cur is None:
            cur = {
                "id": "0",
                "entry": False,
                "params": "0",
                "returns": "0",
                "regs": "0",
                "consts": [],
                "insts": [],
            }
            protos.append(cur)

        if line.startswith(".params "):
            cur["params"] = line.split(None, 1)[1].strip()
        elif line.startswith(".returns "):
            cur["returns"] = line.split(None, 1)[1].strip()
        elif line.startswith(".regs "):
            cur["regs"] = line.split(None, 1)[1].strip()
        elif line.startswith(".const "):
            consts = cur["consts"]
            assert isinstance(consts, list)
            consts.append(line.split(None, 1)[1].strip())
        else:
            insts = cur["insts"]
            assert isinstance(insts, list)
            insts.append(line)

    out_blocks: list[str] = []
    for p in protos:
        lines: list[str] = []
        entry_tag = " [entry]" if p["entry"] else ""
        lines.append(f"; === Proto #{p['id']}{entry_tag} ===")
        lines.append(
            f"; Params: {p['params']}  |  Returns: {p['returns']}  |  Max Regs: {p['regs']}"
        )

        consts = p["consts"]
        assert isinstance(consts, list)
        if consts:
            lines.append("")
            lines.append(f"; === Constants Pool ({len(consts)}) ===")
            for idx, cval in enumerate(consts):
                if cval.startswith(("0x", "0X")):
                    lines.append(f"  K{idx:<3} = {_format_const_preview(cval)}")
                else:
                    lines.append(f"  K{idx:<3} = {cval}")

        insts = p["insts"]
        assert isinstance(insts, list)
        lines.append("")
        lines.append(f"; === Instructions ({len(insts)}) ===")
        for pc, inst in enumerate(insts):
            parts = inst.split(None, 1)
            mnemonic = parts[0]
            operands = parts[1] if len(parts) > 1 else ""
            annot = ""
            if mnemonic == "Jmp":
                try:
                    sbx = int(operands)
                    annot = f" -> [{pc + 1 + sbx:04d}]"
                except ValueError:
                    pass
            elif mnemonic in ("Jz", "Jnz") and "," in operands:
                _, off_str = operands.rsplit(",", 1)
                try:
                    sbx = int(off_str.strip())
                    annot = f" -> [{pc + 1 + sbx:04d}]"
                except ValueError:
                    pass
            if operands:
                lines.append(f"  [{pc:04d}] {mnemonic:<14}{operands}{annot}")
            else:
                lines.append(f"  [{pc:04d}] {mnemonic}")
        out_blocks.append("\n".join(lines))

    return "\n\n".join(out_blocks)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Pretty-print Zenith canonical AST S-expressions or Module ASM."
    )
    parser.add_argument(
        "mode",
        choices=("auto", "ast", "disasm"),
        nargs="?",
        default="auto",
        help="Input format (default: auto-detect).",
    )
    parser.add_argument(
        "file",
        nargs="?",
        help="Optional input file path (reads stdin when omitted).",
    )
    args = parser.parse_args(argv)

    raw = Path(args.file).read_text(encoding="utf-8") if args.file else sys.stdin.read()
    mode = args.mode
    if mode == "auto":
        mode = "ast" if raw.lstrip().startswith("(") else "disasm"

    formatted = format_sexpr(raw) if mode == "ast" else format_disasm(raw)
    print(formatted)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
