# Zenith Language Syntax Specification

**Last updated:** 2026-12-30

This document describes the concrete grammar and syntax of the Zenith programming language as implemented in the compiler parser.

### Lexical Notes

- Block comments `/* ... */` may nest. An unterminated block comment produces an `ILLEGAL` token at the line and column of the outermost opening `/*`, not at EOF.
- Labels use a leading apostrophe (`'name`). The exact name `_` is reserved for wildcard discard and is rejected as a label declaration or reference.
- `where` is not a keyword. It is an ordinary identifier until generic/trait bounds introduce it in Phase 5.

---

## 1. Top Level & Declarations

A Zenith program is a sequence of statements and top-level declarations terminated by `EOF`.

```ebnf
program          := statement* EOF

statement        := ";"* 
                  ( func_decl
                  | struct_decl
                  | let_stmt
                  | return_stmt
                  | break_stmt
                  | continue_stmt
                  | assign_stmt
                  | expr_stmt
                  )
```

### Function Declarations
Functions can optionally be exported with `pub` and declare parameters and return types.

```ebnf
func_decl        := "pub"? "func" IDENT "(" param_list? ")" ( "->" type_annotation )? block_expr
param_list       := param ( "," param )* ","?
param            := ( IDENT | "_" ) ":" type_annotation
```

*Example:*
```zenith
pub func scaled(v: &Vec2, factor: i32) -> (i32, i32) {
    return (v.x * factor, v.y * factor);
}

func noop() {}
```

### Struct Declarations
Structs support either unit form (ending in `;`) or field definitions inside `{}`.

```ebnf
struct_decl      := "pub"? "struct" IDENT ( ";" | "{" field_list? "}" )
field_list       := field ( "," field )* ","?
field            := IDENT ":" type_annotation
```

*Example:*
```zenith
struct Marker;
struct Empty {}
pub struct Vec2 {
    x: i32,
    y: i32,
}
```

---

## 2. Statements

### Variable Declarations (`let`)
Variables are immutable by default unless declared with `mut`. Type annotations are optional and apply to the entire binding pattern.

```ebnf
let_stmt         := "let" pattern ( ":" type_annotation )? "=" expr ";"
```

*Example:*
```zenith
let a = 42;
let typed: i32 = 1;
let mut counter = 0;
let (q, r) = divmod(10, 3);
let (mut sum, _) = try_sum(a, b);
let (x, y): (i64, f64) = (1, 2.5);
```

### Patterns
Patterns are structural templates (the syntactic dual of value constructors) that match, destructure, and bind values in `let` statements (and `match` in Phase 4+).

```ebnf
pattern          := "mut"? IDENT
                  | "_"
                  | "(" pattern ")"                                     (* grouping *)
                  | tuple_pattern

tuple_pattern    := "(" pattern "," ( pattern ( "," pattern )* ","? )? ")"
```

*Notes:*
* `()` is not a valid pattern; use `_` to discard `unit` values.
* `_` is strictly reserved as a wildcard discard: permitted in patterns, function parameter discards (`func f(_: i64)`), and `for _ in iter`, and forbidden as an identifier, type name, declaration name, assignment target, or label.
* `mut` is only permitted on `IDENT` inside `let` statements; it is disallowed on `_`.
* Optional type annotations are placed outside the pattern (`let pattern: Type = expr;`), never nested inside `tuple_pattern`.

### Control Statements
`break` and `continue` are loop-only control statements. Neither takes a value; both can optionally specify a target `LABEL` (targeting an enclosing `for` loop) and must be terminated immediately by `;`. When the label is omitted, they target the innermost enclosing `for` loop.

```ebnf
return_stmt      := "return" expr? ";"
break_stmt       := "break" LABEL? ";"
continue_stmt    := "continue" LABEL? ";"
```

*Example:*
```zenith
return (v.x, v.y);
break;
break 'loop;
continue;
continue 'loop;
```

### Assignments
Assignment and compound assignment (`+=`, `-=`, `*=`, `/=`, `%=`) are statements only (not expressions). Targets must be identifiers, field accesses, index expressions, or dereferences.

```ebnf
assign_stmt      := assign_target assign_op expr ";"
assign_op        := "=" | "+=" | "-=" | "*=" | "/=" | "%="
assign_target    := IDENT | field_access | index_expr | deref_expr
```

*Example:*
```zenith
counter = counter + 1;
counter += 1;
point.x -= 10;
items[0] *= 2;
*ptr = 100;
```

### Expression Statements
Only calls or block-like expressions (`{...}`, `if`, `for`, labeled expressions) are valid statements. Block-like expressions closed by `}` do not require a trailing semicolon.

```ebnf
expr_stmt        := block_like_expr ";"?
                  | call_expr ";"
```

---

## 3. Type Annotations

Zenith supports named types (with optional generic type arguments), references, and tuple types.

```ebnf
type_annotation  := named_type
                  | ref_type
                  | dyn_type
                  | tuple_type

named_type       := IDENT ( "<" type_arg_list ">" )?
type_arg_list    := type_annotation ( "," type_annotation )* ","?

ref_type         := "&" "mut"? type_annotation
dyn_type         := "dyn" named_type
tuple_type       := "(" ")"                                            (* unit type *)
                  | "(" type_annotation "," ( type_annotation ( "," type_annotation )* ","? )? ")"
                  | "(" type_annotation ")"                           (* grouping, resolves to T *)
```

*Example:*
```zenith
i32
Vec<i32>
&Vec2
&mut Vec2
(i32,)
(i32, i32)
()
```

---

## 4. Expressions

Zenith uses Pratt precedence climbing for binary and postfix operations.

```ebnf
expr             := prefix_expr ( infix_op expr )*
```

### Literals & Atoms
```ebnf
literal          := INTEGER
                  | DECIMAL
                  | STRING
                  | "true" | "false" | "null"
                  | tuple_literal
```

*Tuples:*
* `()` is the unit tuple.
* `(expr)` is parenthesized grouping.
* `(expr,)` or `(expr, expr, ...)` is a tuple expression.

### Prefix Expressions
```ebnf
prefix_expr      := literal
                  | IDENT
                  | "!" expr
                  | "-" expr
                  | "*" expr                          (* deref_expr *)
                  | "(" expr ")"                      (* paren_expr or tuple *)
                  | "&" "mut"? expr                   (* borrow: &x or &mut x *)
                  | "new" named_type constructor_args (* heap allocation *)
                  | "mut" "new" named_type constructor_args
                  | struct_init
                  | block_like_expr

constructor_args := "(" arg_list? ")"
                  | "{" field_init_list? "}"
```

*Notes:*
* Heap allocations with `new` can take either constructor argument lists `( ... )` or field initializer lists `{ ... }`.

### Struct Initializers
Struct literals support explicit field initialization and shorthand field punning (`x` expands to `x: x`).

```ebnf
struct_init      := IDENT "{" field_init_list? "}"
field_init_list  := field_init ( "," field_init )* ","?
field_init       := IDENT ( ":" expr )?
```

*Example:*
```zenith
let origin = Vec2 { x: 0, y: 0 };
let shorthand = Vec2 { x, y };
let empty = Empty {};
```

### Block-Like Expressions
Block-like expressions can appear anywhere an expression is expected.

```ebnf
block_like_expr  := block_expr
                  | labeled_expr
                  | if_expr
                  | for_expr

block_expr       := "{" statement* "}"

labeled_expr     := LABEL ":" ( block_expr | if_expr | for_expr )

if_expr          := "if" expr block_expr
                    ( "else" ( if_expr | block_expr ) )?

for_expr         := "for" block_expr                             (* infinite loop *)
                  | "for" expr block_expr                        (* while loop *)
                  | "for" ( IDENT | "_" ) "in" expr block_expr   (* for-in loop *)
```

*Notes (Block-Like Expressions):*
* Bare `struct_init` (`Foo { ... }`) and `new Foo { ... }` are disallowed directly inside `if` conditions, `for` conditions, and `for-in` iterables so `{` unambiguously starts the body block; wrap them in parentheses (`if (Foo { x: 1 }) { ... }`).
* `if` accepts **block bodies only**. Arrow `if` (`if cond => expr`) and `else =>` are currently disabled; `=>` is reserved for `match` in Phase 4. A bare block without `else` still has type `unit`.
* Labels remain valid on `block_expr`, `if_expr`, and `for_expr`. `break` and `continue` only target `for` loops (without values); value-yielding from static block-like expressions (`block`, `if`) is migrating to `give`.
* `where [...]` has been removed. `where` is lexed as an ordinary identifier until Phase 5.

*Example:*
```zenith
// Block & If statements
{
    let tmp = compute(x);
    process(tmp);
}
if ready { process(x); } else if other { process(y); } else { process(z); }

// For loops
for { process(1); }
for ready { process(x); }
for item in items { process(item); }
for item in &list { process(item); }
for item in &mut list { process(item); }
'scan: for item in items { if item == target { break 'scan; } }
```

### Infix Operations
```ebnf
infix_op         := binop
                  | "as" type_annotation              (* primitive cast *)
                  | "." IDENT                         (* field access *)
                  | "(" arg_list? ")"                 (* call *)
                  | "[" expr "]"                      (* index *)

arg_list         := expr ( "," expr )* ","?

binop            := "or"
                  | "and"
                  | "==" | "!="
                  | "<"  | "<=" | ">" | ">="
                  | "+"  | "-"
                  | "*"  | "/"  | "%"
```

---

## 5. Operator Precedence (Low to High)

Precedence is strictly enforced during expression climbing:

| Level | Precedence Name | Operators | Associativity | Description |
| :---: | :--- | :--- | :---: | :--- |
| **0** | `P_LOWEST` | | | Lowest base precedence |
| **1** | `P_OR` | `or` | Left | Logical OR |
| **2** | `P_AND` | `and` | Left | Logical AND |
| **3** | `P_EQUALS` | `==`, `!=` | Left | Equality comparisons |
| **4** | `P_LESSGREATER` | `<`, `<=`, `>`, `>=` | Left | Relational comparisons |
| **5** | `P_SUM` | `+`, `-` | Left | Addition, subtraction |
| **6** | `P_PRODUCT` | `*`, `/`, `%` | Left | Multiplication, division, remainder |
| **7** | `P_CAST` | `as` | Left | Type cast (`expr as T`) |
| **8** | `P_UNARY` | `!`, `-`, `*` (deref), `&`, `&mut`, `new`, `mut new` | Right | Unary prefix operators |
| **9** | `P_POSTFIX` | `.`, `(args)`, `[index]` | Left | Member access, call, and indexing share one postfix level |
