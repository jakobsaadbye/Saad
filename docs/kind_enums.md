# Kind enums

A struct with a `kind` and structs that embed it is a family of types behind one pointer: a `*Node` is a name, a
binary expression or a return. A kind enum says which struct goes with which kind, so that checking the kind gives the
type, without a cast.

```odin
NodeKind :: enum {
    @embed expr:      ExprKind,      // the values of ExprKind are values of NodeKind, and .expr is all of them
    @embed statement: StmtKind,
    comment,
}
ExprKind :: enum { name: Name, binary: Binary }
StmtKind :: enum { return: Return, exprStmt: ExprStmt }

Node   :: struct { kind: NodeKind; text: string; }
Expr   :: struct { @embed head: Node; type: string; }
Stmt   :: struct { @embed head: Node; }
Name   :: struct { @embed head: Expr; name: string; }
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

## Subtypes

* `value: Type` gives a value of an enum its subtype: the struct that a struct holding that kind is. It is not a
  payload: the enum is still a number, and `value: Type = 5` gives it a number too.
* The subtype embeds the struct that has the kind as its first member, e.g `Binary` embeds `Expr`, which embeds
  `Node`, so a pointer to one is a pointer to the other. Otherwise it is an error where the kind is checked.

## Embedded enums

* `@embed name: OtherEnum` spreads the values of `OtherEnum` into the enum, numbered where it is embedded:
  `NodeKind.name` is 0, `.binary` 1, `.return` 2, `.exprStmt` 3 and `.comment` 4.
* An `ExprKind` is a `NodeKind` where one is wanted (`k: NodeKind = ExprKind.binary`), but not the other way around.
* The name of the group, e.g `.expr`, is all of its values: `k == .expr` is `k >= .name && k <= .binary`. It is for
  `==`, `!=` and the cases of a switch, since it isn't one value.
* The subtype of a group is the deepest struct that the subtypes of its values all embed, e.g `Expr` for `.expr`.
* An enum is embedded in one enum, which numbers it, so its values can't have numbers of their own.

## Narrowing

`x.kind == .v` with a local or a parameter `x` that is a pointer gives `x` the type of a pointer to the subtype of `.v`,
where the check is known to be true:

* the block of the `if`, and the `else` (and `else if`s) of `x.kind != .v`;
* the right side of `&&`, and of `||` after `x.kind != .v`; `!` turns it around;
* the cases of `switch x.kind`. A case of a group takes the values that the other cases don't name.

`x.kind` can be a member of an embedded struct, e.g `e.kind` of an `e: *Expr` is `e.head.kind`.

`x = value` ends the narrowing: `x` has its declared type again after it. In a loop inside the narrowing it is an
error, since the code before it in the loop would have the wrong type in the next round. Give the value to another
variable instead.

The compiler's code is `check_enum_group()`, `kind_check()` and `push_narrowings()` in `typer.c`.
