# Kind enums

A struct with a `kind` and structs that embed it is a family of types behind one pointer: a `*Node` is a name, a
binary expression or a return. A kind enum says which struct goes with which kind, so that checking the kind gives the
type, without a cast.

```odin
NodeKind :: enum: Node {        // the struct it is the kind of
    expr: Expr {                 // a group: a name, its subtype, and the values in its braces
        name:    Name,           // 0
        binary:  Binary,         // 1
        literal: Literal {       // groups can be in groups
            int: IntLiteral,     // 2
            str: StrLiteral,     // 3
        },
    },
    statement: Stmt {
        return:   Return = 100,  // a number of its own, like any enum value
        exprStmt: ExprStmt,      // 101
    },
    comment,                     // 102
}

Node   :: struct { kind: NodeKind; text: string; }   // the base: its one NodeKind member is its kind
Token  :: struct { kind: NodeKind; line: int; }      // just holds the value: no narrowing, no checks
Expr   :: struct { @embed head: Node; type: string; }
Binary :: struct { @embed head: Expr; op: string; left: *Expr; right: *Expr; }
...

describe :: (n: *Node) -> string {
    switch n.kind {
        case .binary    { return fmt.sprint("(% % %)", describe(n.left), n.op, describe(n.right)); }   // n is a *Binary
        case .expr      { return n.type; }                                                             // n is an *Expr
        case .statement { return "statement"; }
        case .comment   { return "comment"; }
    }
}
```

## The base, values and groups

* `enum: Node` names the base: the struct the enum is the kind of. The base has one member of the enum, its kind. An
  enum with subtypes names its base. Another struct can hold a value of the enum, e.g `Token`, which is just a value.
* The enum is a plain integer. Its values are numbered in the order they are written, inside groups or not, and
  `= n` gives a value its number, as in any enum. A group has no number of its own.
* `value: Type` gives a value its subtype: the struct that a struct holding that kind is. It is not a payload.
* `name: Type { ... }` is a group: a name for the values written in its braces, and the subtype they all have in
  common. The type can be left out, `name { ... }`. A value without a subtype of its own has the subtype of its group.
* A subtype embeds the subtype of the group it is in as its first member, or the base when it is in no group with a
  subtype, e.g `Binary` embeds `Expr`, which embeds `Node`. So a pointer to one is a pointer to the other. This is
  checked with the enum, where its file is checked, also when no kind is ever checked.
* The name of a group, e.g `.expr`, is all of its values: `k == .expr` is `k >= 0 && k <= 3`, or a compare for each value
  when other values are between them. It is for `==`, `!=` and the cases of a switch, since it isn't one value.

## Narrowing

`x.kind == .v`, with the kind of the base and a local or a parameter `x` that is a pointer, gives `x` the type of a pointer to the subtype of `.v`,
where the check is known to be true:

* the block of the `if`, and the `else` (and `else if`s) of `x.kind != .v`;
* the right side of `&&`, and of `||` after `x.kind != .v`; `!` turns it around;
* the cases of `switch x.kind`. The cases of values come first, then those of groups, the groups inside others first,
  so a case of a group takes the values that the other cases don't name.
* the rest of the block after an `if` without an `else` whose block always leaves (`return`, `throw`, `break` or
  `continue`), with what its condition is when it is false, e.g

  ```odin
  if n.kind != .binary { return ""; }
  return n.op.text();   // n is a *Binary
  ```

`x.kind` can be a member of an embedded struct, e.g `e.kind` of an `e: *Expr` is `e.head.kind`. A `Code` parameter is
an `*ast.Code`, so `c.kind == .function` narrows it too, also when its kind is known while compiling and the `if` is
folded. Only the kind of a local or a parameter narrows: to narrow `v.type`, give it to a local first,
`type := v.type;`.

`x = value` ends the narrowing: `x` has its declared type again after it. In a loop inside the narrowing it is an
error, since the code before it in the loop would have the wrong type in the next round. Give the value to another
variable instead.

The compiler's code is `parse_enum_items()` in `parser.c`, and `check_kind_enum()`, `kind_subtype()`, `kind_check()`, `push_narrowings()`
and `group_comparison()` in `typer.c`.
