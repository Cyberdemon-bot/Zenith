# Zenith Virtual Machine & Bytecode ISA Specification

**Last updated:** 2026-12-16

This document describes the architecture, binary instruction encoding, execution semantics, calling convention, runtime traps, and text assembly syntax of the Zenith VM.

---

## 1. Execution Architecture & Limits

The Zenith VM is a **register-based Three-Address Code (TAC)** bytecode interpreter using tail-call threaded dispatch (`STEP_TABLE[DISPATCH_SIZE]` with `ZN_MUSTTAIL` / `[[clang::musttail]]` when `ZN_HAS_MUSTTAIL` is enabled, or a `while` loop fallback). Call frames are stored inline in `State` (`std::array<CallFrame, MAX_CALL_FRAMES>` + `m_FrameCount`) with zero heap indirection, and the `Opcode::Call` handler splits hot frame push (`TryPushFrame`) from the cold stack-growth/trap path (`ZN_NOINLINE ZN_COLD StepCallSlow`) so the fast path compiles as a frameless leaf tail call.

| Constant | Value | Meaning |
|---|---|---|
| `DEFAULT_STACK_SIZE` | `4096` slots | Initial `Value` stack capacity per `State` (32 KiB); grows dynamically on demand |
| `MAX_STACK_SIZE` | `65536` slots | Maximum `Value` stack capacity per `State` (512 KiB) |
| `MAX_CALL_FRAMES` | `256` frames | Maximum call stack depth |
| `INVALID_REG` | `255` | Sentinel; valid per-frame register indices are `R0..R254` (max `MaxRegs = 255`) |
| `MAX_Bx` | `65535` | Maximum constant pool index / proto ID (`uint16_t`) |
| `DISPATCH_SIZE` | `63 / 256` | Active dispatch table slots across `30` opcodes |

### Module & Proto
- **`Module`**: Owns flat bytecode (`m_Code`), constant pool (`m_Constants`), prototype table (`m_Protos`), and an optional `EntryProto` (`HasEntry()` checks `m_EntryProto != INVALID_PROTO`). Once `Freeze()` is called, the `Module` is immutable and safe to share across multiple `State` instances and threads.
- **`Proto`**: Metadata slice (20 bytes) for a single compiled function:
  - `CodeOffset`, `CodeCount` — slice in `Module::m_Code`
  - `ConstOffset`, `ConstCount` — slice in `Module::m_Constants`
  - `NumParams` — total parameter register slots
  - `MaxRegs` — peak register count (`NumParams <= MaxRegs <= 255`)
  - `NumReturn` — total return register slots

---

## 2. Value Representation

Every VM register and constant pool entry is an **8-byte, 8-byte-aligned, trivially copyable** `Value` struct storing raw `uint64_t u64` bits and accessed via `std::bit_cast` (`GetAs<T>` / `SetAs<T>`):

```cpp
struct Value {
    uint64_t u64 = 0;
};
```

### VM Types (`Type`)
`U32`, `I32`, `F32`, `U64`, `I64`, `F64`, `REF`, `None`

### 32-Bit Zero-Extension Invariant
- `Value::SetAs<Type::U32 / Type::I32 / Type::F32>` writes the 32-bit value (or bit-cast float) into the low 32 bits and **zero-extends** into `u64` (upper 32 bits are `0`).
- This allows `Jz`, `Jnz`, and `LNot` to uniformly test `regs[a].u64 == 0` regardless of operand width.
- **`LoadImm` caveat:** `LoadImm` sign-extends a 16-bit signed immediate (`int16_t`) into `regs[a].i64` (setting the upper 32 bits to `0xFFFFFFFF` for negative values). Therefore, negative constants of `<= 32-bit` types (`i8`, `i16`, `i32`) must be loaded via `LoadConst` rather than `LoadImm`.

---

## 3. Instruction Encoding & Dispatch Table

Every instruction is a fixed **32-bit word**:

```
 31       24 23                                  0
+-----------+-------------------------------------+
| Slot (8b) |            Operands (24b)           |
+-----------+-------------------------------------+
```

### Formats (`Format`)
| Format | Bit Layout | Operands |
|---|---|---|
| `iNone` | `slot(8)` | No operands |
| `iABC` | `slot(8) \| a(8) \| b(8) \| c(8)` | Three 8-bit fields (`a`, `b`, `c`) |
| `iABx` | `slot(8) \| a(8) \| Bx(16)` | 8-bit `a`, unsigned 16-bit `Bx` |
| `iAsBx` | `slot(8) \| a(8) \| sBx(16)` | 8-bit `a`, signed 16-bit `sBx` (`int16_t`) |
| `iAx` | `slot(8) \| Ax(24)` | Unsigned 24-bit `Ax` |

### In-Order Prefix Operand Extraction (`Instruction::Extract`)
`Instruction::Extract<F, N = FormatArity<F>()>()` slices only the leading `N` operands of format `F` in order at compile time (`std::index_sequence<N>`). In `Executor.cpp`, `ZN_EXTRACT(fmt, ...)` uses this to bind only the prefix operands used by each handler (e.g., `ZN_EXTRACT(iABC, a, b)` for `Mov`, `Neg`, `LNot`, `RetN`, and `ZN_EXTRACT(iABC, a)` for `Ret`).

### Slot Aliasing (`SLOT_ALIASES`)
Typed opcodes store one specialized handler per variant in `STEP_TABLE`. Integer two's-complement operations and pointer equality share handlers via compile-time slot aliasing:
- `Add`, `Sub`, `Mul`: `I32 -> U32`, `I64 -> U64`
- `Eq`, `Ne`: `I32 -> U32`, `I64 -> U64`, `REF -> U64`

---

## 4. Opcode Reference (30 Opcodes, 63 Dispatch Slots)

### Data Movement & Constants
| Opcode | Format | Variants | Syntax | Semantics |
|---|---|---|---|---|
| `LoadConst` | `iABx` | `None` (1) | `LoadConst Ra, Kx` | `regs[a].u64 = consts[Bx].u64` |
| `LoadImm` | `iAsBx` | `None` (1) | `LoadImm Ra, sBx` | `regs[a].i64 = static_cast<int64_t>(sBx)` |
| `Mov` | `iABC` | `None` (1) | `Mov Ra, Rb` | `regs[a].u64 = regs[b].u64` (`c` ignored) |
| `MovN` | `iABC` | `None` (1) | `MovN Ra, Rb, count` | Overlap-safe copy of `c` consecutive slots from `regs[b..b+c-1]` to `regs[a..a+c-1]` (forward if `a < b`, backward if `a > b`, no-op if `c == 0` or `a == b`). Asserts `a + c <= 256` and `b + c <= 256` (assembler enforces `a + c <= 255` and `b + c <= 255`). |

### Arithmetic
| Opcode | Format | Variants | Syntax | Semantics |
|---|---|---|---|---|
| `Add` | `iABC` | `U32`, `U64`, `F32`, `F64` (4; aliases `I32`, `I64`) | `Add.T Ra, Rb, Rc` | `regs[a].SetAs<T>(regs[b] + regs[c])` (wrapping for integers) |
| `Sub` | `iABC` | `U32`, `U64`, `F32`, `F64` (4; aliases `I32`, `I64`) | `Sub.T Ra, Rb, Rc` | `regs[a].SetAs<T>(regs[b] - regs[c])` (wrapping for integers) |
| `Mul` | `iABC` | `U32`, `U64`, `F32`, `F64` (4; aliases `I32`, `I64`) | `Mul.T Ra, Rb, Rc` | `regs[a].SetAs<T>(regs[b] * regs[c])` (wrapping for integers) |
| `Div` | `iABC` | `F32`, `F64` (2) | `Div.T Ra, Rb, Rc` | `regs[a].SetAs<T>(regs[b] / regs[c])` (IEEE-754) |
| `DivS` | `iABC` | `I32`, `I64` (2) | `DivS.T Ra, Rb, Rc` | Signed `b / c`; traps `DivisionByZero` if `c == 0`, `IntegerOverflow` if `b == INT_MIN && c == -1` |
| `DivS8` | `iABC` | `None` (1) | `DivS8 Ra, Rb, Rc` | Signed 8-bit `i8(b) / i8(c)` stored sign-extended in `I32`; traps `DivisionByZero` if `c == 0`, `IntegerOverflow` if `b == -128 && c == -1` |
| `DivS16` | `iABC` | `None` (1) | `DivS16 Ra, Rb, Rc` | Signed 16-bit `i16(b) / i16(c)` stored sign-extended in `I32`; traps `DivisionByZero` if `c == 0`, `IntegerOverflow` if `b == -32768 && c == -1` |
| `DivU` | `iABC` | `U32`, `U64` (2) | `DivU.T Ra, Rb, Rc` | Unsigned `b / c`; traps `DivisionByZero` if `c == 0` |
| `RemS` | `iABC` | `I32`, `I64` (2) | `RemS.T Ra, Rb, Rc` | Signed `b % c`; traps `DivisionByZero` if `c == 0`, `IntegerOverflow` if `b == INT_MIN && c == -1` |
| `RemS8` | `iABC` | `None` (1) | `RemS8 Ra, Rb, Rc` | Signed 8-bit `i8(b) % i8(c)` stored sign-extended in `I32`; traps `DivisionByZero` if `c == 0`, `IntegerOverflow` if `b == -128 && c == -1` |
| `RemS16` | `iABC` | `None` (1) | `RemS16 Ra, Rb, Rc` | Signed 16-bit `i16(b) % i16(c)` stored sign-extended in `I32`; traps `DivisionByZero` if `c == 0`, `IntegerOverflow` if `b == -32768 && c == -1` |
| `RemU` | `iABC` | `U32`, `U64` (2) | `RemU.T Ra, Rb, Rc` | Unsigned `b % c`; traps `DivisionByZero` if `c == 0` |
| `Neg` | `iABC` | `I32`, `I64`, `F32`, `F64` (4) | `Neg.T Ra, Rb` | For `I32`/`I64`, wrapping `0 - u` (UB-free at `INT_MIN`); for `F32`/`F64`, `-regs[b]` |

### Comparison & Logic
| Opcode | Format | Variants | Syntax | Semantics |
|---|---|---|---|---|
| `Eq` | `iABC` | `U32`, `U64`, `F32`, `F64` (4; aliases `I32`, `I64`, `REF`) | `Eq.T Ra, Rb, Rc` | `regs[a].u64 = (regs[b] == regs[c]) ? 1 : 0` |
| `Ne` | `iABC` | `U32`, `U64`, `F32`, `F64` (4; aliases `I32`, `I64`, `REF`) | `Ne.T Ra, Rb, Rc` | `regs[a].u64 = (regs[b] != regs[c]) ? 1 : 0` |
| `Lt` | `iABC` | `U32`, `I32`, `F32`, `U64`, `I64`, `F64` (6) | `Lt.T Ra, Rb, Rc` | `regs[a].u64 = (regs[b] < regs[c]) ? 1 : 0` |
| `Le` | `iABC` | `U32`, `I32`, `F32`, `U64`, `I64`, `F64` (6) | `Le.T Ra, Rb, Rc` | `regs[a].u64 = (regs[b] <= regs[c]) ? 1 : 0` |
| `LNot` | `iABC` | `None` (1) | `LNot Ra, Rb` | `regs[a].u64 = (regs[b].u64 == 0) ? 1 : 0` |

### Type Conversion
| Opcode | Format | Variants | Syntax | Semantics |
|---|---|---|---|---|
| `Cast` | `iABC` | `None` (1) | `Cast Ra, Rb, CastKind` | Converts `regs[b]` to `regs[a]` according to `CastKind` in operand `c` (see Section 5) |

### Control Flow
Offsets in `Jmp`, `Jz`, and `Jnz` are relative to the **next** instruction (`ip` after fetch, i.e., `pc + 1 + sBx`).

| Opcode | Format | Variants | Syntax | Semantics |
|---|---|---|---|---|
| `Jmp` | `iAsBx` | `None` (1) | `Jmp sBx` / `Jmp label` | Unconditional `ip += sBx` |
| `Jz` | `iAsBx` | `None` (1) | `Jz Ra, sBx` / `Jz Ra, label` | If `regs[a].u64 == 0`, `ip += sBx` |
| `Jnz` | `iAsBx` | `None` (1) | `Jnz Ra, sBx` / `Jnz Ra, label` | If `regs[a].u64 != 0`, `ip += sBx` |

### Functions & Termination
| Opcode | Format | Variants | Syntax | Semantics |
|---|---|---|---|---|
| `Call` | `iABx` | `None` (1) | `Call Ra, Proto#Bx` | Saves caller `IP`, pushes new frame for `Proto[Bx]` with `StackOffset = caller.StackOffset + a` (growing `m_Stack` up to `MAX_STACK_SIZE` if needed); traps on `CallStackOverflow` or `RegisterStackOverflow` |
| `Ret` | `iABC` | `None` (1) | `Ret Ra` | Single-slot / unit return: copies `regs[a]` to `regs[0]` (if `a != 0`). If `frame_depth == 1`, halts cleanly keeping the entry frame alive for inspecting `R[0]`; otherwise pops the frame and resumes caller. |
| `RetN` | `iABC` | `None` (1) | `RetN Ra, count` | Multi-slot return: copies `regs[a..a+b-1]` forward into `regs[0..b-1]` (if `b != 0 && a != 0`; assembler enforces `a + count <= 255`). If `frame_depth == 1`, halts cleanly keeping the entry frame alive for inspecting `R[0..b-1]`; otherwise pops the frame and resumes caller. |
| `Halt` | `iNone` | `None` (1) | `Halt` | Saves `IP` on current frame and halts execution cleanly |

---

## 5. `CastKind` Sub-Opcodes (33 Kinds)

Used in operand `c` of `Opcode::Cast`:

| Category | `CastKind` | Behavior |
|---|---|---|
| Small-int wrapping truncation | `TruncI8`, `TruncI16` | Sign-extends low 8/16 bits of `src.u64` to `int32_t`, then `SetAs<Type::I32>` (zero-extended to `u64`) |
| Small-uint wrapping truncation | `TruncU8`, `TruncU16` | Masks low 8/16 bits of `src.u64` to `uint32_t`, then `SetAs<Type::U32>` |
| Integer width | `I32ToI64`, `I64ToI32` | Sign-extends `i32 -> i64`, or truncates `i64 -> i32` (`SetAs<Type::I32>`) |
| Int to float | `I32ToF32`, `I32ToF64`, `U32ToF32`, `U32ToF64`, `I64ToF32`, `I64ToF64`, `U64ToF32`, `U64ToF64` | Standard C++ numeric cast stored via `SetAs<F32/F64>` |
| Float to int | `F32ToI8`, `F32ToU8`, `F32ToI16`, `F32ToU16`, `F32ToI32`, `F32ToU32`, `F32ToI64`, `F32ToU64`, `F64ToI8`, `F64ToU8`, `F64ToI16`, `F64ToU16`, `F64ToI32`, `F64ToU32`, `F64ToI64`, `F64ToU64` | Saturating truncation cast (`NaN -> 0`, out-of-range clamped to target `[min, max]`) stored via `SetAs<I32/U32/I64/U64>` |
| Float width | `F32ToF64`, `F64ToF32` | Widening / narrowing float conversion |
| Boolean | `ToBool` | `dst.u64 = (src.u64 != 0) ? 1 : 0` |

---

## 6. Calling Convention (Register Window Overlap)

The VM uses an overlapping register window between caller and callee frames:

1. **Caller argument placement:** Caller packs argument slots contiguously starting at `R[a]` (`R[a .. a + N - 1]`).
2. **`Call Ra, Proto#id`:** Callee frame starts at `new_regs = caller_regs + a`, so `callee.R[0..N-1]` directly aliases `caller.R[a..a+N-1]`.
3. **Stack capacity check (hot/cold split):** `Executor::TryPushFrame` checks `m_FrameCount < MAX_CALL_FRAMES` and `newOffset + proto.MaxRegs <= m_Stack.size()` on the hot path. Only when capacity is exceeded does `Call` branch to `ZN_NOINLINE ZN_COLD Executor::StepCallSlow`, which calls `Executor::PushFrame` → `Executor::EnsureStack` → `State::GrowStack` (doubling capacity up to `MAX_STACK_SIZE`, or trapping `CallStackOverflow` / `RegisterStackOverflow`).
4. **Return (`Ret Ra` / `RetN Ra, count`):**
   - `Ret Ra` copies `callee.R[a]` into `callee.R[0]` (for scalars and `unit`); `RetN Ra, count` copies `count` (`b`) consecutive slots from `callee.R[a .. a + b - 1]` into `callee.R[0 .. b - 1]` (using forward iteration, safe because `a >= 0`).
   - Since `callee.R[0 .. b - 1]` aliases `caller.R[call_a .. call_a + b - 1]`, the caller immediately observes all return values starting at `R[call_a]`.
   - Caller must ensure `MaxRegs >= call_a + max(NumParams, NumReturn)`.
5. **Entry frame return:** When `Ret` or `RetN` executes at `frame_depth == 1`, execution halts without popping the entry frame so the host can read `state.Reg(0..M-1)`.

---

## 7. Runtime Traps (`RuntimeErrorCode`)

When a runtime trap fires (`ZN_TRAP`), `Executor::Execute()` halts immediately, returns `false`, and populates `State::GetError()` with `{ code, proto_id, pc }` (where `pc` is the 0-based index of the faulting instruction, and the faulting frame's `IP` points to the faulting instruction):

| `RuntimeErrorCode` | Cause |
|---|---|
| `None` | No error |
| `DivisionByZero` | `DivS`, `DivU`, `RemS`, or `RemU` with divisor `0` |
| `IntegerOverflow` | `DivS`, `DivS8`, `DivS16`, `RemS`, `RemS8`, or `RemS16` with `INT_MIN / -1` (or `%`) |
| `CallStackOverflow` | `Call` when `m_FrameCount >= MAX_CALL_FRAMES` (`256`) |
| `RegisterStackOverflow` | `Call` when `newOffset + callee.MaxRegs > MAX_STACK_SIZE` (`65536`) |

---

## 8. Canonical Module Assembly & Disassembly Syntax

`Disassembler::Disassemble(const Module&)` emits a lossless, machine-canonical text format with zero human decoration (`Module -> Disassemble -> Assemble -> Module` is bit-exact). For human-readable annotated listings (PC indices, resolved jump arrows, and constant previews), pipe the output into `python3 scripts/pretty.py disasm`.

### Directives & Labels
- `; ...` or `// ...` — line comments
- `.proto [<id>] [entry]` — begins a prototype block inside `Assembler::Assemble(Module&, ...)`; optional sequential 0-based `<id>` and `entry` marker (if omitted across the module, defaults entry to the last proto)
- `.entry <id>` — optional standalone module-level entry selector
- `.params <N>` — sets `Proto::NumParams` (`0..254`, defaults to `0`)
- `.returns <N>` — sets `Proto::NumReturn` (`0..254`, defaults to `0`)
- `.regs <N>` — sets `Proto::MaxRegs` (`0..255`; if omitted, auto-computed as `max(NumParams, NumReturn, highestReg + 1)`; explicit `.regs` smaller than required registers is rejected)
- `.const 0x<hex>` — pushes raw 64-bit `Value` bits (canonical disassembler form, lossless for all float/int bit patterns)
- `.const <Type> <value>` — typed constant sugar (`I32`, `U32`, `I64`, `U64`, `F32`, `F64`, `REF`), referenced as `K0`, `K1`, ...
- `<label>:` — defines a jump target label resolved during assembly

### Instruction Formatting & Validation
- Typed ops use `.Type` suffix (e.g., `Add.I64 R2, R0, R1`, `Lt.F32 R3, R1, R2`); untyped 1-variant ops (including `DivS8`, `DivS16`, `RemS8`, `RemS16`) forbid `.Type` suffixes.
- Register operands accept `R0`..`R254` (rejected at `>= INVALID_REG`, i.e., `255+`).
- Exact operand arity, constant pool indices (`K<bx>`), call targets (`Proto#<bx>`), non-empty proto bodies, and jump bounds are strictly validated by `Assembler`.
- Special forms:
  - `Mov Ra, Rb`
  - `MovN Ra, Rb, count`
  - `Cast Ra, Rb, CastKind`
  - `LoadConst Ra, K0`
  - `LoadImm Ra, -42`
  - `Call Ra, Proto#1`
  - `Ret Ra` / `RetN Ra, count`
  - `Jmp label` / `Jz Ra, label` / `Jnz Ra, label` (or signed numeric offset `+sBx` / `-sBx`)
