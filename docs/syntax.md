# Zenith Language Syntax Specification

**Last updated:** 2026-12-16

This document describes the concrete grammar and syntax of the Zenith programming language as implemented in the compiler parser.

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
Patterns are structural templates (the syntactic dual of value constructors) that match, destructure, and bind values in `let` statements and `where` clauses (and `match` in Phase 4+).

```ebnf
pattern          := "mut"? IDENT
                  | "_"
                  | "(" pattern ")"                                     (* grouping *)
                  | tuple_pattern

tuple_pattern    := "(" pattern "," ( pattern ( "," pattern )* ","? )? ")"
```

*Notes:*
* `()` is not a valid pattern; use `_` to discard `unit` values.
* `_` is strictly reserved as a wildcard discard: permitted in patterns, function parameter discards (`func f(_: i64)`), and `for _ in iter`, and forbidden as an identifier, type name, declaration name, or assignment target.
* `mut` is only permitted on `IDENT` inside `let` statements; it is disallowed on `_` and anywhere inside `where` bindings.
* Optional type annotations are placed outside the pattern (`let pattern: Type = expr;`, `where [pattern: Type = expr]`), never nested inside `tuple_pattern`.

### Control Statements
`break` and `continue` can optionally specify a target label to break out of or continue an outer enclosing loop (or labeled block for `break`). `break` can also optionally return an expression value, while `continue` takes no value and must be terminated immediately by `;`. When the label is omitted, they apply to the innermost enclosing loop.

```ebnf
return_stmt      := "return" expr? ";"
break_stmt       := "break" LABEL? expr? ";"
continue_stmt    := "continue" LABEL? ";"
```

*Example:*
```zenith
return (v.x, v.y);
break;
break 42;
break 'loop;
break 'outer 42;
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
expr_stmt        := block_like_expr ( "where" "[" binding_list? "]" ";" | ";"? )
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

if_expr          := "if" expr ( "=>" expr_no_where | block_expr ) 
                    ( "else" ( if_expr | "=>" expr_no_where | block_expr ) )?

for_expr         := "for" block_expr                             (* infinite loop *)
                  | "for" expr block_expr                        (* while loop *)
                  | "for" ( IDENT | "_" ) "in" expr block_expr   (* for-in loop *)
```

*Notes (Block-Like Expressions):*
* Bare `struct_init` (`Foo { ... }`) and `new Foo { ... }` are disallowed directly inside `if` conditions, `for` conditions, and `for-in` iterables so `{` unambiguously starts the body block; wrap them in parentheses (`if (Foo { x: 1 }) { ... }`).
* Directly after `=>`, an unlabeled `{ ... }` block is rejected (`=> 'label: { ... }` is permitted).
* Arrow branches (`=> expr_no_where`) parse at `P_WHERE` precedence so `if c => a else => b where [a = 1, b = 2]` scopes `where` over the entire `if` expression. To attach `where` to a single branch, parenthesize it: `if c => (a where [a = 1]) else => b`.

*Example:*
```zenith
// Block & Label
let v = 'outer: {
    if ready { break 'outer 1; }
    break 'outer 2;
};

// If expressions (arrow or block bodies)
let a = if x > 0 => 1 else => 0;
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
infix_op         := "where" "[" binding_list? "]"     (* scoped local bindings *)
                  | binop
                  | "as" type_annotation              (* primitive cast *)
                  | "." IDENT                         (* field access *)
                  | "(" arg_list? ")"                 (* call *)
                  | "[" expr "]"                      (* index *)

binding_list     := binding ( "," binding )* ","?
binding          := pattern ( ":" type_annotation )? "=" expr

arg_list         := expr ( "," expr )* ","?

binop            := "or"
                  | "and"
                  | "==" | "!="
                  | "<"  | "<=" | ">" | ">="
                  | "+"  | "-"
                  | "*"  | "/"  | "%"
```

*Notes (`where`):*
* `where` is non-associative and terminal: neither another `where [...]` nor any infix/postfix operator (e.g., `+`, `as`, `.`, `()`, `[]`) may follow `]` directly without wrapping the `where` expression in parentheses (`(a where [a = 1]) + 2`).
* An empty binding list (`expr where []`) is syntactically accepted and treated as a no-op.

*Example (`where`):*
```zenith
return q * 10 + r where [(q, r) = divmod(a, b)];
let dot = x * u + y * v where [(x, y) = p1, (u, v) = p2];
let scaled = a + b where [(a, b): (i32, i32) = (1, 2)];
```

---

## 5. Operator Precedence (Low to High)

Precedence is strictly enforced during expression climbing:

| Level | Precedence Name | Operators | Associativity | Description |
| :---: | :--- | :--- | :---: | :--- |
| **0** | `P_LOWEST` | | | Lowest base precedence |
| **1** | `P_WHERE` | `where [...]` | Non-assoc | Scoped local bindings |
| **2** | `P_OR` | `or` | Left | Logical OR |
| **3** | `P_AND` | `and` | Left | Logical AND |
| **4** | `P_EQUALS` | `==`, `!=` | Left | Equality comparisons |
| **5** | `P_LESSGREATER` | `<`, `<=`, `>`, `>=` | Left | Relational comparisons |
| **6** | `P_SUM` | `+`, `-` | Left | Addition, subtraction |
| **7** | `P_PRODUCT` | `*`, `/`, `%` | Left | Multiplication, division, remainder |
| **8** | `P_CAST` | `as` | Left | Type cast (`expr as T`) |
| **9** | `P_UNARY` | `!`, `-`, `*` (deref), `&`, `&mut`, `new`, `mut new` | Right | Unary prefix operators |
| **10** | `P_CALL` | `.`, `(args)` | Left | Member access, function call |
| **11** | `P_INDEX` | `[index]` | Left | Array / collection indexing |
