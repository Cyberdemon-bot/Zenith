# Zenith Language Semantics

**Last updated:** 2026-12-16

---

## 1. Philosophy

### 1.1 Core principles

- **"No magic"** — every abstraction has visible cost; every effect is traceable.
- **Go-like ergonomics** — simple surface, transparent depth.
- **Byte-identical** — struct layout matches native ABI (FFI-first).
- **Hybrid VM + native** — bytecode is default; native is acceleration.

### 1.2 Explicit cost

- No hidden allocation, hidden dispatch, or hidden conversion.
- Implicit behaviors are forbidden unless documented and bounded.
- `#[native]` is explicit — never compiler auto-detected.

### 1.3 Hybrid execution model

| Layer | Description |
|---|---|
| VM | Register-based bytecode interpreter (default) |
| Native | Startup-JIT/AOT for `#[native]`-marked functions |
| Boundary | FFI bridge with explicit marshaling |

Every feature must work in **3 states**: bytecode-only, native-only, bridged.

---

## 2. Type System

### 2.1 Static typing & local constraint-based inference

- Types are resolved at compile time.
- Inference is **local** (per-function bidirectional typing + local `ConstraintSolver`); no global Hindley-Milner inference.
- Supported Phase 3 scalar types: `i8`, `i16`, `i32`, `i64`, `u8`, `u16`, `u32`, `u64`, `f32`, `f64`, `bool`, and unit `()`.
  - The unit type and unit value are represented by the empty tuple **`()`**.
- **Constraint resolution pipeline (per function):**
  1. **Pass 1 (`Eq`):** Unify all equality constraints.
  2. **Pass 2 (Fixed-point propagation):** Iteratively solve `UnaryOp`, `BinaryOp`, `Cast`, `IntLit`, and `FloatLit` constraints until no further progress.
  3. **Numeric literal fallback:** Default one unresolved numeric literal at a time (**`i64`** for integers, **`f64`** for floats) and re-run Pass 2 so linked constraints converge before defaulting remaining literals.
  4. Any type variable still unresolved after solving reports `CannotInferType`.
- **Literal range checking & negative folding:**
  - Numeric literals are range-checked against their resolved target type (`LiteralOutOfRange`), supporting unsigned values up to `18446744073709551615` for `u64`.
  - Unary `-` applied directly to an integer literal is folded prior to range checking so signed minimum bounds (`-128` for `i8`, `-32768` for `i16`, `-2147483648` for `i32`, `-9223372036854775808` for `i64`) are accepted without overflow.
- **Explicit casts only:** `expr as T` — no implicit widening or narrowing.

```zenith
let x = 5;           // x: i64 (default integer literal)
let y = 3.14;        // y: f64 (default float literal)
let z: i8 = -128;    // folded negative literal, valid i8 min bound
let w = z as i64;    // explicit cast
```

### 2.2 Operators & primitive casts

All binary operators require both operands to have the **exact same type** (no implicit promotion).

| Group | Operators | Allowed operand types | Result type |
|---|---|---|---|
| Arithmetic | `+`, `-`, `*`, `/` | Any numeric (`i8`–`i64`, `u8`–`u64`, `f32`, `f64`) | Same as operand |
| Modulo | `%` | Integer only (`i8`–`i64`, `u8`–`u64`) | Same as operand |
| Equality | `==`, `!=` | Numeric, `bool`, `unit`, or tuples (recursively) | `bool` |
| Ordering | `<`, `<=`, `>`, `>=` | Numeric only | `bool` |
| Logical | `and`, `or`, `!` | `bool` only (`and`/`or` short-circuit) | `bool` |
| Unary negation | `-` | Signed numeric (`i8`–`i64`, `f32`, `f64`; unsigned disallowed) | Same as operand |

**Primitive cast (`expr as T`) rules:**
- **Allowed:** `T -> T`, `numeric <-> numeric`, `bool <-> integer`.
- **Disallowed:** `float <-> bool`, any cast involving `unit`, and any cast involving tuples (`CoerceFailure`).

**Compound assignment (`+=`, `-=`, `*=`, `/=`, `%=`) rules:**
- Statement-only (not expressions); target must be mutable (`mut`).
- Enforces the exact same operand compatibility as the underlying binary operator (`+`, `-`, `*`, `/`, `%`): `bool`, `tuple`, `unit`, and `f64 %=` report `OperandTypeMismatch`; applies small-integer wrapping truncation and division/remainder runtime traps.

**Phase 3 runtime arithmetic & conversion semantics:**
- **Integer overflow:** Two's complement **wrapping** for `+`, `-`, `*`, and unary `-`.
- **Small integers (`i8`, `i16`, `u8`, `u16`):** Stored in 32-bit register slots (zero-extended to 64-bit `Value`) and truncated via wrapping `CastKind::TruncI8/I16/U8/U16`.
- **Division & remainder traps:** Integer division/remainder by `0` traps with `DivisionByZero`; signed `INT_MIN / -1` and `INT_MIN % -1` trap with `IntegerOverflow` uniformly across **all** signed widths (`i8`, `i16`, `i32`, `i64`).
- **Floating-point comparisons:** Full IEEE-754 `NaN` semantics (backed directly by VM `Eq`, `Ne`, `Lt`, `Le`).
- **`float as int` edge cases:** Deterministic **saturating casts** (`NaN -> 0`, `±Inf` and out-of-range floats clamp to target `[min, max]`, matching Rust `as` / Wasm `trunc_sat`) uniformly across **all** integer widths (`i8`–`i64`, `u8`–`u64`).

### 2.3 Variables, mutability & scoping

- `let` bindings are **immutable by default**; reassignment requires `mut` (`ImmutableAssignment` otherwise).
- **Shadowing** is allowed in nested block scopes; redeclaring an identifier in the same scope is a compile error (`RedeclaredIdentifier`).
- **Functions** are top-level only in Phase 3: duplicate function names are rejected (`DuplicateFunction`), and nested functions are rejected (`UnsupportedFeature`).

### 2.4 Type categories

| Category | Storage | Copy semantics | Identity |
|---|---|---|---|
| **Value (primitive)** | Register | Deep | No |
| **Value (tuple)** | Register block (flattened) | Deep | No |
| **Value (struct)** | Register block / arena | Deep | No |
| **Value (array wrapper)** | Register (ptr+len) | Shallow (share data) | No |
| **Reference (class)** | Register (ptr) | Shallow (same object) | Yes |
| **Borrowed (`&T`)** | Register (ptr) | Shallow | No |

### 2.5 Null

- **Not present in Phase 3.**
- Parser may accept `null` literal; compiler rejects with error.
- Future semantics TBD.

### 2.6 Generics & traits

- **Deferred to Phase 4+.**
- `dyn Shape` — trait object, interface-like.
- Generic functions — syntax TBD.

### 2.7 Type consistency at merge points

**Principle:** every control flow path reaching a program point must carry the same type.

- Break values in a breakable construct: all-or-none and same type (mixed = compile error).
- If-else branches: must unify to the same type (or `unit` when `else` is omitted).
- Return statements: must match the function's return type.
- **Non-diverging value expressions:** Value-producing expressions (`if`/`else`, `match`, `let` initializers) require every branch to produce a value of the expected type; control-flow jumps (`return`, `break`, `continue`) do not act as a bottom (`Never`) type.

### 2.8 Tuples, Patterns & `where` Expressions (Phase 3.5)

#### Tuples
- **Opaque representation (no ABI / layout guarantee):** Unlike `struct` (which is byte-identical to native ABI), a tuple `(T1, T2, ...)` makes **no memory-layout or ABI guarantee**. The compiler and VM have full control over its physical representation (in Phase 3.5, flattened into $\sum \text{slots}(T_i)$ consecutive registers, where `unit` = 0 slots and scalar = 1 slot). Tuples have deep copy semantics and no identity.
- **No casting or ordering; structural equality supported:** `as` casts, structural reinterpretation, and ordering operators (`<`, `<=`, `>`, `>=`) on tuples are forbidden (e.g., `((i64, i64), i64)` cannot be cast to `(i64, i64, i64)` or to a struct). Tuple type equality is strictly structural (same arity and matching element types at every nesting level). Value equality (`==`, `!=`) is supported recursively across tuples and `unit` (left-to-right eager evaluation of both operands, element-wise short-circuiting with IEEE-754 float semantics).
- **Value-level immutability (no `.0` indexing):** Tuple elements cannot be indexed directly or mutated in place, and no implicit reference to an element can be taken. A `mut` variable holding a tuple can only be rebound as a whole (`t = (3, 4);`). Elements are extracted solely by pattern matching.
- **1-tuple symmetry:** `()` is `unit` (expression/type only); `(expr)` / `(T)` / `(p)` is grouping; `(expr,)` / `(T,)` / `(p,)` denotes a 1-element tuple.

#### Patterns
- **First-class definition:** A pattern is a structural template — the syntactic dual of a value constructor — that performs three roles without converting types or creating implicit references:
  1. **Matching:** verifies that a value conforms to the described shape (or value).
  2. **Destructuring:** unpacks sub-values according to structure while preserving their original types.
  3. **Binding:** introduces statically typed **value bindings** into the current scope using value semantics (copy/move). Attaching `mut` in `let` turns a binding into a mutable variable (writable storage location).
- **Irrefutable vs. Refutable:** `let` and `where` accept only *irrefutable patterns* (`IdentPattern`, `Wildcard`, `TuplePattern`) that always match any value of the target type. *Refutable patterns* (literals, enum/struct variants) belong to `match` (Phase 4). Unpacking a non-tuple or wrong-arity tuple with a `TuplePattern` reports `PatternMismatch` (`E0237`).
- **Wildcard `_`:** Strictly reserved as a wildcard discard; forbidden as an identifier, type name, declaration name, or assignment target. Permitted in binding patterns (`let _ = ...;`, `let (a, _) = ...;`, `where [_ = ...]`), function parameter discards (`func f(_: i64, _: i64)`), and `for _ in iter`. Evaluates the RHS completely (preserving side effects), discards the value, introduces no symbol, and cannot take `mut`.
- **Empty tuple `()` vs. Pattern:** `let () = noop();` is rejected by the parser; discard `unit` values with `let _ = noop();` or a bare call statement `noop();`.
- **Duplicate bindings:** Binding the same identifier more than once in the same pattern (`let (a, a) = (1, 2);`) or the same `where [...]` list (`where [a = 1, a = 2]`) is a compile error (`RedeclaredIdentifier`).

#### `where [...]` Expressions
- **Syntax:** `expr where [pattern (: type)? = value, ...]` (non-associative and terminal; neither chained `where` nor infix/postfix operators may follow `]` without parentheses, e.g., `(a where [a = 1]) + 2`). Arrow `if` branches parse at `P_WHERE` precedence so `if c => a else => b where [a = 1, b = 2]` scopes `where` over the entire `if` expression (matching `a + b where [...]`).
- **Semantics:** Introduces a child scope strictly for `expr`, behaving like immutable `let` bindings. Each binding has a single static `CTType` (inferred from RHS or pinned via `: type`), is evaluated once, and forbids `mut`. Because bindings are immutable value bindings, the compiler is free to elide copies (reusing rvalue temp slots or immutable lvalue slots) without changing observable behavior.
- **Evaluation order & sequential visibility:** Bindings are evaluated left-to-right **before** `expr`; later bindings may reference earlier bindings in the same `[...]` (e.g., `a + b where [a = 1, b = a + 1]`).
- **Scoping:** Shadowing outer-scope names is allowed (consistent with nested block scopes); duplicate names within the same `where [...]` report `RedeclaredIdentifier`.
- **Empty `where []`:** Syntactically accepted and treated as a no-op by the type checker and code generator.

---

## 3. Memory Model

### 3.1 Storage tiers

| Tier | Storage | Used for | GC scan |
|---|---|---|---|
| Register | `Value[255]` per frame (`R0..R254`) | Scalars, tuples, small structs | No |
| Arena | Frame-local byte buffer | Structs > 32B, escape | No |
| GC heap | VM-managed | Arrays, strings, objects | Yes |

### 3.2 Struct representation

**Semantic guarantee:** struct is **byte-identical** to native ABI.

- `sizeof`, `offsetof`, `alignof` follow C rules.
- Padding between fields per natural alignment.
- `&struct` yields a valid pointer for FFI, memcpy, serialization.

**Implementation tiers:**

- Struct ≤ 32 bytes, non-escaping → **register block** (N consecutive slots).
- Struct > 32 bytes, or escaping → **arena** (frame-local byte offset).
- Scalarization (SROA) — deferred optimization.

### 3.3 Array

```zenith
let a = i32[100];      // array<i32>, value wrapper {ptr, len}, data on heap
let b = i32[n];        // runtime size n
```

- **Array is a value type** — wrapper `{ptr, len}` is a 2-word value.
- **Data is GC-managed** on heap.
- **Copy is shallow** — copies wrapper, shares data.
- **No `new T[n]`** — `T[n]` is the only allocation syntax for arrays.
- **Fixed size** — no grow after allocation.
- **Bounds check** always runtime; panic on OOB.
- **Sub-slicing** deferred to Phase 4.
- **OOM handling** — panic with message.

### 3.4 Vec

- **`Vec<T>` is a library type**, not primitive.
- Layout: `{ buf: array<T>, len: usize }` — 3-word value.
- `push` grows by reallocating an array of 2× capacity.
- **Copy shares buffer**; `len` is independent per copy.

### 3.5 String

- **`String` is a library type** (T3 stdlib).
- **Literal is borrowed slice** `&[u8]` — zero allocation.
- Owned string explicit: `String::from(...)` or `.to_string()`.

```zenith
let s = "hello";              // &[u8], borrowed, zero alloc
let owned = s.to_string();    // String, owned, 1 alloc
```

- **No SSO, no interning** in Phase 3.
- **No native support** — String is pure bytecode implementation.

### 3.6 Dict

- **`Dict<K, V>` is a library type** (T3 stdlib).
- Syntax: `{ "key": value, ... }` — Python-style.
- Empty dict: `{}` in expression context.
- Disambiguation: after `=`, `{` starts dict; in statement position, `{` starts block.
- Implementation: open addressing (VM-aware, not chaining).

### 3.7 Class

- **Reference type, heap-allocated, GC-managed.**
- **Has identity** — reference comparison, not structural.
- Instantiated with `new Foo(args)`.
- Syntax details TBD (deferred to Phase 4).

### 3.8 Allocation syntax

| Syntax | Meaning | Return |
|---|---|---|
| `T[n]` | Array allocation | `array<T>` (value) |
| `new Foo(args)` | Class instantiation | `&Foo` (reference) |
| `new Foo at ptr` | Placement construction | `&Foo` (Phase 4+) |

**`new` is only for object construction**, never for memory allocation.

---

## 4. Control Flow

### 4.1 Blocks

- **Value defaults to `unit`**; there is no implicit last-expression value.
- **Value via labeled break:** `break 'label value;`
- A block without any `break` in a context expecting a non-`unit` type is a compile error (`BlockMissingBreak`).

```zenith
let v = 'outer: {
    if ready { break 'outer 1; }
    break 'outer 2;
};
```

### 4.2 If

**Two syntaxes, one `IfExpr` AST node** (handled directly by `TypeChecker` and `CodeGen`, with no separate AST desugaring pass):

```zenith
// Arrow form (single-expression body)
let x = if c => 1 else => 2;
if ready => process(x); // valid because process(x) has type unit

// Block form
if c { do_something(); }
```

**Rules:**
- Condition must have type `bool`.
- Arrow form's body must be a **single expression** (an unlabeled `{ }` block directly after `=>` is rejected, while labeled expressions such as `=> 'blk: { ... }` are permitted).
- When `else` is **present**, both branches must unify to the same type.
- A labeled `if` (`'f: if ... { break 'f v; } else if ... { ... } else { ... }`) supports breaking with a value from `{ }` branches (as well as mixing `{ }` and `=>` branches); when expecting a non-`unit` type, no `{ }` branch may fall through without `break 'f`.
- When `else` is **omitted** (in either block or arrow form), the `IfExpr` has type **`unit`**; if the `then` branch produces a non-`unit` type (e.g. `let a = if c => 5;`), the compiler rejects it with `TypeMismatch`.
- `else if` nests `IfExpr` directly (inheriting the enclosing `if` label's non-fallthrough rules).
- `else` without `if`, `=>`, or `{ }` → error.

### 4.3 For loops

**No `while` keyword. No C-style for.**

| Syntax | Equivalent | Value type |
|---|---|---|
| `for cond { }` | while loop | Always **`unit`** (`break value;` is a compile error, as the loop may execute 0 times) |
| `for { }` | infinite loop | Type of its `break value;` (or `unit` if no value break; missing `break` in a non-`unit` context → `BlockMissingBreak`) |
| `for x in iter { }` | iterator protocol | Deferred to Phase 4 |

### 4.4 Break & continue

| Form | Behavior |
|---|---|
| `break;` | Nearest enclosing `for` loop (unlabeled `break` does not target a labeled block) |
| `break value;` | Exit nearest enclosing `for {}` loop with value |
| `break 'label;` | Exit labeled construct (`for`, `if`, or block) |
| `break 'label value;` | Exit labeled construct with value |
| `continue;` | Nearest `for` loop |
| `continue 'label;` | Labeled `for` loop |

**Consistency rule:** within one breakable construct, all breaks must carry the same type (or all carry no value / `unit`). Mixed = compile error (`BreakTypeMismatch`).

### 4.5 Labeled constructs

Any of `BlockExpr`, `IfExpr`, `ForExpr` can be labeled:

```zenith
'outer: { break 'outer 1; }
'maybe: if ready { break 'maybe; }
'forever: for { break 'forever; }
```

**Labeled construct = breakable scope.** `continue` is only valid when targeting an enclosing `for` loop (`InvalidContinue`).

---

## 5. Functions & Calling Convention

### 5.1 Register window convention

- **Arguments:** caller places at `regs[a..a+N-1]`, where `N` is the total parameter register slot count (1 slot per scalar, $\sum$ element slots per tuple).
- **Return values:** callee places at `regs[0..M-1]`, which aliases `caller.regs[a..a+M-1]` via register window overlap (`Ret a` for 0–1 slots or `RetN a, count` for multi-slot returns copies `regs[a..a+count-1]` to `regs[0..count-1]` before popping the frame).
- **Caller reserves** `max(N, M)` consecutive registers starting at `a`.

### 5.2 Multi-return (Phase 3.5)

```zenith
func divmod(a: i64, b: i64) -> (i64, i64) {
    return (a / b, a % b);
}
```

- Encoded as `Ret a` for `unit`/`1`-slot scalar returns, and `RetN a, count` for multi-slot tuple returns (`count = SlotCount(ret_type)`).
- Forward-copy safety: `a > 0` implies safe forward iteration.

### 5.3 All-paths return & Main function

- **All-paths return (Phase 3.5):** Every function with a non-`unit` return type must return (or diverge via an unbreakable `for {}`) on all reachable control-flow paths (`MissingReturn`). Verified in `TypeChecker` via a single-pass `reachable` state machine.
- Every program **must define `func main`** (`MissingMainFunction`).
- **Valid signature:** 0 parameters, return type must be **`unit`** or **`i64`** (`InvalidMainSignature`).
- `Ret`/`RetN` executed in the outermost frame (`frame_depth == 1`) halts execution cleanly while keeping the main frame alive for return-value inspection at `R[0]` (`Halt` is also supported).

---

## 6. Borrowing & References

### 6.1 Reference syntax

- `&T` — immutable reference
- `&mut T` — mutable reference (`&mut x` in expressions)
- `*T` — raw pointer (FFI, unsafe)

### 6.2 Dereferencing

- **No auto-deref.** Explicit `*p` required.
- `(*p).field` — must write explicit deref before field access.

### 6.3 Borrow checker

- **Compile-time** checking (deferred to Phase 4).
- **Simplified** for Phase 3 — no borrow checking at all.
- **Gradual lifetime** (Phase 5+): plain `&T` for internal, `Maybe<&T>` for boundary.

---

## 7. Unsafe Code

### 7.1 Unsafe block semantics

```zenith
unsafe {
    // GC does not collect any allocation in this block
    // Escape = Undefined Behavior
    // Compiler warns if escape detected, but does not reject
}
```

- **Allocation protection:** every allocation inside unsafe block is pinned (GC skips).
- **Escape = UB:** if object escapes block, dangling after block ends. VM may crash, corrupt, or work by chance.
- **Warning only:** compiler emits warning for detectable escape, does not fail compilation.
- **No runtime check:** no overhead; user bears responsibility.

### 7.2 Placement new

```zenith
unsafe {
    let buf = u8[sizeof(Foo)];
    let f = new Foo { ... } at buf;
    // f valid only within unsafe block
}
```

- **POD types only** for safe placement (compiler enforces in Phase 4+).
- **Non-POD requires `unsafe`** — GC may not scan raw memory.
- **Pinning** scoped to block; escape = UB.

### 7.3 When to use unsafe

- FFI boundary (wrap C pointers)
- Custom allocators
- Manual memory layout
- **Never** for "avoid borrow checker" — use structured code instead.

---

## 8. Native Code

### 8.1 Marking

```zenith
#[native]
func fast_hash(data: &[u8]) -> u64 { ... }
```

- **Explicit marking only** — no auto-detection.
- **Justification required** (comment convention): hardware access, hot path (profile-driven), or FFI.
- **Bytecode fallback required** — same function must have bytecode implementation for portability/debug.

### 8.2 Stdlib rule

- **Stdlib is 100% bytecode.** No `#[native]` in stdlib (CI enforced).
- Exception whitelist: syscall, atomic, SIMD builtin (~50 functions).
- If stdlib is not fast enough → fix algorithm, not add native.

### 8.3 Compilation pipeline

- Startup JIT/AOT for `#[native]` functions.
- Compile in background thread; block first call only if needed.
- **Cache compiled code to disk** (`.znc-cache`), reload on next startup.
- **Fallback to bytecode** on compile failure.

### 8.4 Target ratios

- Bytecode: **85-95%** of user code.
- Native: **5-15%** — hardware access, hot paths, FFI.
- Native must never be the **only** implementation of a feature.

---

## 9. Compilation Strategy

### 9.1 Compiler pipeline (Phase 3 / 3.5)

```
Source
  ↓ [Lexer + Parser]    immutable flat DOD AST (AstView)
AstView (Syntax)
  ↓ [TypeChecker]       signature collection, TypeTable interning, bidirectional check + ConstraintSolver, break/scope validation
AstView (+ node_types)
  ↓ [Lowerer]           linear semantic-strategy side-table pass (LoweringKind: Intrinsic, ShortCircuit, StructuralEq)
AstView (+ lowerings)
  ↓ [CodeGen]           single-pass tree-walker (multi-slot tuples, TuplePattern, WhereExpr, compound assignment, arrow if / else-if)
Frozen Module (Bytecode)
```

- **No intermediate representation (IR), no separate AST desugar pass, no CFG.**
- **No optimization** in Phase 3 (constant folding, peephole deferred to Phase 3.5+).
- **Unified Diagnostics (`Diagnostics.def`):** Parser (`100–105`), TypeChecker (`200–291`), CodeGen (`300–302`: `RegisterOverflow`, `ConstantPoolOverflow`, `JumpOffsetOverflow`).

### 9.2 Register allocator

- **2-tier LIFO stack with `ScopeFrame` watermarks** — `local_top` (parameters and local variables scoped by block/expression depth, saved as `{local_top, reg_top}` per scope so scoped expressions like `WhereExpr` embedded in larger expressions never clobber live temps) + `reg_top` (expression temporaries freed via `TempGuard`), tracking `max_regs`.
- **Multi-slot allocation & copy:** `AllocLocal`/`AllocTemp` reserve `TypeTable::SlotCount(type)` contiguous slots (`0` for `unit` or `((), ())`). `EmitCopy` emits `Opcode::Mov` for 1 slot and `Opcode::MovN` for $\ge 2$ slots.
- Destination-driven `CompileExpr(node, dst)` avoids redundant copies.
- Max 255 registers per function (`RegisterOverflow` if exceeded; `INVALID_REG = 255`).

### 9.3 Metadata preservation (Deferred to Phase 3.5 / 4+)

Not emitted in the current 24-byte `Proto`. Planned for Phase 3.5 / 4+ debugging and optimization:
- **Line map** (pc → source line)
- **Loop metadata** (range, header, exit)
- **Variable bindings** (name → register per pc range)

### 9.4 Bytecode format

- Register-based Three-Address Code (TAC), **not SSA** (registers can be reassigned).
- 32-bit instruction: 8-bit dispatch slot (`0..255`), 24-bit operands (`iNone`, `iABC`, `iABx`, `iAsBx`, `iAx`).
- **63 / 256 dispatch slots** currently used across **30 opcodes** (see [vm.md](vm.md) for the full ISA spec):
  - **Slot Aliasing:** `I32→U32`, `I64→U64`, `REF→U64` on `Add`, `Sub`, `Mul`, `Eq`, `Ne`.
  - **Signed/Unsigned split:** `DivS`/`DivS8`/`DivS16`/`DivU`, `RemS`/`RemS8`/`RemS16`/`RemU`, `Lt`, `Le` (`Neg` supports signed integer `I32`/`I64` and float `F32`/`F64` only).
  - **Floating-point:** `Div` (`F32`, `F64`), plus `F32`/`F64` variants on `Add`/`Sub`/`Mul`/`Neg`/`Eq`/`Ne`/`Lt`/`Le`.
  - **Multi-slot register copy:** `Opcode::MovN` (`iABC`) performs overlap-safe directional copy of `c` consecutive slots (`regs[b..b+c-1] -> regs[a..a+c-1]`).
  - **Type conversions:** single-slot `Opcode::Cast` (`iABC`) with 33 `CastKind` sub-opcodes (including saturating `F32/F64 -> I8/U8/I16/U16/I32/U32/I64/U64`).
- **32-bit zero-extension invariant:** `Value::SetAs<Type::I32/U32/F32>` zero-extends into `u64`. Because `LoadImm` sign-extends `int16_t` into `i64`, `CodeGen` only uses `LoadImm` for `i64` or non-negative `0..32767` values of `<= 32-bit` types (negative `i8`/`i16`/`i32` constants go through `LoadConst`).

### 9.5 Module & Proto

- **Module** owns frozen bytecode, constant pool buffers, and single-assignment `EntryProto` (`SetEntry`/`GetEntry`/`HasEntry`).
- **Proto** is pure metadata (20 bytes): code/const offsets & counts, `NumParams`, `MaxRegs`, `NumReturn`.
- **Module is immutable after `Freeze()`** — safe to share across `State` instances and threads.

---

## 10. Error Handling & Runtime Traps

### 10.1 User-level error handling

- **Not present in Phase 3.**
- Phase 3.5: multi-return (Go-style `(T, Error)`).
- No exceptions, no panic-to-catch in Phase 3.
- `null` = unimplemented (deferred).

### 10.2 VM runtime traps (Phase 3)

The VM enforces runtime safety traps without crashing the host process:
- `DivisionByZero` — integer `/` or `%` by `0`.
- `IntegerOverflow` — signed `INT_MIN / -1` or `INT_MIN % -1` (`DivS`/`RemS`).
- `CallStackOverflow` — call frame depth limit exceeded.
- `RegisterStackOverflow` — register stack capacity exceeded.

On a trap, `Executor::Execute()` halts immediately, returns `false`, and stores an 8-byte `RuntimeError` (`code`, `proto_id`, `pc`) in `State`.

---

## 11. Phase Plan

| Phase | Scope | Est. time |
|---|---|---|
| **3** | Scalar compiler: `i8`–`u64`/`f32`/`f64`/`bool`/`unit`, `as` cast, basic control flow, single-return function call | 5 weeks |
| **3.5** | Struct (register block + arena), tuple/multi-return, array, string, dict, error handling, debug metadata | 3-4 weeks |
| **4** | Borrow checker, for-in, iterator protocol, methods, match, class | 2 months |
| **5** | GC, unsafe block, FFI bridge, generic, trait/dyn | 3 months |
| **6** | PGO (`--profile=trace.json`), speculation, `#[native]` JIT | 2 months |
| **7** | Full JIT (copy-and-patch or template) | 3-6 months |

### Phase 3 / 3.5 implemented scope

**IN (implemented):**
- Types: `i8`, `i16`, `i32`, `i64`, `u8`, `u16`, `u32`, `u64`, `f32`, `f64`, `bool`, unit `()`, tuples `(T1, T2, ...)`
- Expressions: literal, identifier, paren, unary, binary (including structural tuple `==`/`!=`), `as` cast, call, tuple, `where [...]`, block, `if` (block, arrow, and labeled forms), `for` (`for cond` / `for {}`), labeled block/`if`/`for`
- Statements: `let` (irrefutable patterns, typed & untyped, `mut`), `assign` & arithmetic compound assign (`+=`, `-=`, `*=`, `/=`, `%=`), `return`, `break`, `continue`, expr-stmt
- Functions: top-level declarations, wildcard `_` parameters, single & multi-return (`Ret` / `RetN`), all-paths return check

**OUT (remaining Phase 3.5 / Phase 4+):**
- Struct instantiation, field access, Frame Arena
- Array, `T[n]` (syntax under review)
- String, string literal
- Dict (syntax under review)
- Borrow, deref
- For-in, iterator
- Match (refutable patterns)
- Class, `new`
- Generic, trait, dyn
- Unsafe block, placement new
- GC
- Native marking & JIT

**Verified criteria:**
- Benchmark programs compile and run correctly: `fib(n)`, `gcd(a, b)`, `prime_counting(n)`, `factorial(n)`, matrix power
- Bit-exact Disassembler → Assembler round-trip via Canonical Module ASM (`compile → disassemble → assemble → disassemble & run`)
- Type/control errors detected at compile time (mixed `break`, non-`unit` `if` without `else`, `break value` in `for cond`, literal out-of-range, invalid casts, strict `_` wildcard)
- Runtime traps caught cleanly (`DivisionByZero`, `IntegerOverflow` across `i8`–`i64`, stack overflow)

---

## 12. Open Questions (non-blocking for Phase 3)

- **Class semantics:** inheritance, method dispatch, nullability — Phase 4 decision.
- **Match patterns:** refutable patterns (literals, enum/struct variants) & exhaustiveness checking — Phase 4 decision (`Pattern` AST foundation already implemented in Phase 3.5).
- **Error handling:** Go-style multi-return vs `Result<T, E>` — Phase 3.5 decision.
- **Trait syntax:** `trait Shape { ... }` — Phase 5 decision.
- **Generic function:** `func id<T>(x: T) -> T` — Phase 5 decision.
- **Static memory:** `static BUF: u8[N]` — Phase 5 decision.
- **Array sub-slicing:** `a[i..j]` — Phase 4 decision.

---

## 13. Design Invariants

These must never be violated:

1. **Byte-identical structs** — layout matches native ABI always.
2. **`new` only for object construction** — never for memory allocation.
3. **Stdlib is pure bytecode** — no `#[native]` in shipped library.
4. **Unsafe escape is UB** — no runtime check, user responsibility.
5. **Break value consistency** — no mixed value/no-value in the same breakable construct.
6. **Missing `else` yields `unit`** — a non-`unit` `then` branch without `else` (block or arrow form) is a compile-time type error.
7. **No auto-deref** — explicit `*p` always required.
8. **Value types have no identity** — comparison by content, not reference.
9. **Module is immutable after `Freeze()`** — safe to share.
10. **Type consistency at merge points** — every path carries the same type.
11. **No diverging value expressions** — value-producing expressions (`if`, `match`, `where`, `let` RHS) must yield values on all branches; control jumps stay at statement level.
12. **Opaque tuple layout** — tuples make no ABI/layout guarantee and forbid `as` casts or structural reshaping.

---

## 14. Changelog

### 2026-12-09
- Enabled structural value equality (`==`, `!=`) for `unit` and nested/compound tuples (`CanCompareEq`, deep groundness via `HasUnresolvedVar` in `ConstraintSolver::SolveBinaryOp`, eager-operand + leaf short-circuit `EmitStructuralEq`).
- Unified compiler passes around a single `AstView` and added standalone `Lowerer` (`LoweringKind` side-table pass between `TypeChecker` and `CodeGen`).

### 2026-12-08
- Completed Phase 3.5 **Tuples, Patterns, `where [...]` & Multi-Return** end-to-end across `TypeTable`, `ConstraintSolver` (`HasUnresolvedVar`, `PoisonVars`, watermarked `Resolve`), `TypeChecker` (`PatternMismatch`), `CodeGen` (`ScopeFrame` live-temp safety, multi-slot `AllocLocal`/`AllocTemp`, `EmitCopy`, `BindPattern`, `CompileTuple`, `CompileWhere`), and multi-return `Call`/`Return`.
- Added VM `Opcode::MovN` (58 / 256 dispatch slots across 25 opcodes), in-order prefix operand extraction (`Instruction::Extract<F, N>` + `ZN_EXTRACT`), and standalone VM ISA spec ([docs/vm.md](vm.md)).
- Added statement-only **arithmetic compound assignment** (`+=`, `-=`, `*=`, `/=`, `%=`) across Lexer, Parser, TypeChecker, and CodeGen.

### 2026-12-03
- Formalized **Pattern** as a first-class language concept (structural template: matching, destructuring, value binding; irrefutable vs. refutable; `_` wildcard and duplicate-binding rules).
- Locked **Tuple** semantics: opaque compiler/VM-controlled representation (no ABI/layout guarantee), forbidden `as` cast/reshape, value-level immutability, and no `==`/`!=` in Phase 3.5.
- Updated **`where [...]`** to support optional type annotations (`pattern (: type)? = expr`), sequential left-to-right visibility, outer-scope shadowing, and no-op empty `where []`.

### 2026-12-01
- Documented Phase 3.5 **All-paths return** check (`reachable` state machine in `TypeChecker`) and the **non-diverging value expressions** design invariant.
- Added **Section 2.8 (Tuples, Patterns & `where` Expressions)**: flattened register-block tuples, `let` destructuring + `where [...]` immutable alias bindings (no `.0` index access), explicit left-to-right pre-evaluation order for `where`, and 1-tuple `(T,)` vs grouping `(T)` symmetry.

### 2026-11-22 (Supersedes `sematic_11022026.md`)
- Consolidated into a single self-contained `docs/semantics.md` matching the implemented Lexer, Parser, TypeChecker, and VM.
- Documented the 2-pass `ConstraintSolver` pipeline, negative literal folding, operator/cast compatibility matrix, wrapping integer arithmetic, small-integer truncation, and Phase 3 `float as int` edge-case policy.
- Updated `IfExpr` rules (arrow form allows omitted `else` when the `then` branch is `unit`; handled directly without an AST desugar pass) and `for cond` rules (always `unit`, disallowing `break value;`).
- Clarified that empty tuple `()` represents the unit type and value (no `unit` named type; non-empty tuples deferred to Phase 3.5), and documented `mut`/shadowing/top-level function rules and `func main` signature requirements.
- Synced VM & bytecode specs: 57/256 dispatch slots, Slot Aliasing, `Opcode::Ne`/`Opcode::Le` (full IEEE-754 float comparisons), `Opcode::Cast` (25 `CastKind`), `Module::EntryProto`, `Proto::NumReturn`, `LoadImm` 32-bit zero-extension invariant, and VM runtime traps (`DivisionByZero`, `IntegerOverflow`, stack overflows).
- Marked CodeGen debug metadata (line map, loop metadata, variable bindings) as deferred to Phase 3.5 / 4+.
