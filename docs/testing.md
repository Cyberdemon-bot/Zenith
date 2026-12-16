# Zenith Test Infrastructure

**Last updated:** 2026-12-16

Zenith separates test execution into a zero-dependency C++ **`TestWorker`** binary and a Python **`test/runner/`** orchestrator supporting both a headless CLI (`--no-ui`) and an interactive Textual TUI.

---

## 1. Architecture Overview

```
test/cases/*.test
        │
        ▼
test/runner/ (Python Orchestrator)
  ├── testcase.py   Parse .test files, decode VM registers, update snapshots
  ├── planner.py    BFS stage planner, per-stage execution, diff comparison
  ├── worker.py     Subprocess lifecycle, external watchdog timeout, auto-respawn
  ├── reporter.py   Headless CLI formatting & time-unit conversion (auto/us/ms)
  ├── tui.py        Textual Test Explorer (lazy-loaded; never imported with --no-ui)
  └── __main__.py   Entrypoint & strict CLI argument validation
        │  1-command-1-NDJSON over stdin/stdout (stderr reserved for asserts/crashes)
        ▼
TestWorker (C++20 binary: test/worker/*.cpp + ZenithCore + ZenithTools)
  ├── main.cpp      Command loop
  ├── Session.*     Direct compilation & VM session state machine (µs timing)
  └── JsonWriter.h  Minimal zero-dependency JSON encoder
```

### Canonical Dumps & Human Formatting
- `Dumper::DumpAst` emits compact 1-line S-expressions (`INSPECT ast` / `INSPECT types`); `test/runner/testcase.py` (`format_sexpr`) formats them into 2-space indented trees for `.test` snapshots and TUI display.
- `Disassembler::Disassemble` emits lossless canonical Module ASM (`INSPECT disasm`) that round-trips bit-identically through `Assembler::Assemble`.
- Standalone human pretty-printer: `python3 scripts/pretty.py [auto|ast|disasm] [file]` formats 1-line AST S-expressions or annotates canonical Module ASM with `[pc]` indices, resolved `-> [target]` jump arrows, and constant previews (`i32`/`i64`/`f32`/`f64`).

---

## 2. Running Tests

Build `TestWorker` first (or pass `--build` to let the runner invoke `xmake build TestWorker`):

```bash
/opt/homebrew/bin/xmake
```

### Interactive TUI (default)
Requires a Python environment with `rich` and `textual` installed (e.g. `.venv`):

```bash
.venv/bin/python test/runner
.venv/bin/python test/runner --unit us --build
```

- **Shared startup options (TUI & `--no-ui`):** `--unit {auto,us,ms}`, `-t/--timeout MS` (default `2000`, `0` disables), `-b/--build`, `--worker PATH`.
- **TUI keybindings:**
  - `j` / `k` or `↑` / `↓`: navigate test tree
  - `/`: filter tests (`Esc` returns focus to tree)
  - `1` / `2` / `3` / `4`: switch detail tabs (`Status / Diff`, `Source`, `Artifacts`, `Summary`)
  - `t`: cycle time unit (`auto → us → ms → auto`) in place without re-running tests
  - `[` / `]` or drag the vertical divider: resize explorer vs detail pane
  - `r` / `R` / `b`: re-run selected test / run all / rebuild `TestWorker` + run all
  - `u`: update expected snapshot of selected test
  - `f`: toggle failures-only view
  - `q`: quit

### Headless CLI (`--no-ui`)
Runs using only the Python standard library (never imports `textual`):

```bash
python3 test/runner --no-ui
python3 test/runner --no-ui -f stack_grow -v --unit us
python3 test/runner --no-ui --update -f e2e_tuples
python3 test/runner --no-ui --dump -f tc_functions_and_calls
```

**Strict CLI rule:** The following flags are only accepted when `--no-ui` is specified:
- `-f/--filter PATTERN`: substring or regex filter on test name
- `-u/--update`: rewrite `.test` expected sections with actual outputs
- `-v/--verbose`: print per-test status table and per-stage timings
- `-d/--dump`: print intermediate artifacts (`AST`, `TYPES`, `DISASM`, `VM`)
- `--fail-fast`: stop on first failure
- `--no-color`: disable ANSI colors
- `--save PATH`: save plain-text report to file

---

## 3. `TestWorker` Single-Command Protocol

`TestWorker` reads line-oriented commands on `stdin` and writes exactly one NDJSON line per command on `stdout`. Any assertion failure or crash output goes to `stderr`, allowing `WorkerClient` to detect timeouts/crashes, capture `stderr`, kill the process, and respawn a clean worker automatically.

| Command | Payload | Response |
|---|---|---|
| `BEGIN` | — | `{"ok":true}` — resets session state |
| `LOAD <source\|asm> <byte_len>` | `<byte_len>` raw UTF-8 bytes | `{"ok":true}` |
| `STAGE <Parse\|TypeCheck\|Lower\|CodeGen\|Assemble\|Execute>` | — | `{"ok":true,"us":<int>,"errors":[...]}` |
| `INSPECT <ast\|types\|disasm\|vm>` | — | `ast`/`types`/`disasm`: `{"ok":true,"us":<int>,"data":"..."}`; `vm`: `{"ok":true,"trapped":<bool>,"trap":"...","regs":[<u64>...]}` |
| `END` | — | `{"ok":true}` — releases session artifacts |
| `QUIT` | — | Clean exit |

---

## 4. `.test` File Format

Each test file under `test/cases/` starts with an input header (`// === INPUT: SOURCE ===` or `// === INPUT: ASM ===`) followed by one or more expectation sections:

- `// === EXPECTED ERRORS ===` (`LINE:COL [message]`)
- `// === EXPECTED AST ===`
- `// === EXPECTED TYPES ===`
- `// === EXPECTED DISASM ===`
- `// === EXPECTED VM ===` (`R<n> = <value> (<I32|U32|F32|I64|U64|F64|BOOL>)` or `TRAP: ...`)
