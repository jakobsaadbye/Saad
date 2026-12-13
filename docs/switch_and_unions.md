# switch and unions

## switch

```odin
switch status {
    case .open   { ... }
    case .closed                     // cases right after each other share the block
    case .locked { ... }
}

switch score {
    case 90...100 { ... }            // a range, with 100
    case 80..90   { ... }            // a range, without 90
    case 0        { ... }
    else          { ... }            // nothing else matched
}

switch name {
    case "alice" { ... }             // anything that can be compared with ==
}
```

* Each `case` has one value and goes on its own line. Cases on the lines right after each other share the block
  of the last one.
* The first case that matches runs, and nothing else. There is no fallthrough, so `break` and `continue`
  are for the loop around the switch.
* The value is evaluated once.
* `else` must be the last case.
* A switch always has a value to switch on. Use `if` and `else` for conditions.
* A switch on an enum without an `else` must handle every value of the enum. The compiler lists the ones
  that are missing.
* A value that is handled twice is an error.
* A function doesn't need a return after a switch where every case returns, when it has an `else` or handles
  every value of an enum or union. The same goes for an `if` with an `else` where every branch returns.

### Switch expressions

A switch can give a value. Each case has a `=>` and the value, and ends with `;`:

An if that gives a value is an **if-then expression**: `if c then a else b`. It always has an `else`, only the value it
picks runs, and `else if` goes on, e.g `if x < 0 then "negative" else if x == 0 then "zero" else "positive"`. It is a
switch expression on `c` (`case true => a; else => b;`), so its type is found the same way: both values have the type
of the first one, or the type that is wanted, e.g `y: i64 = if big then 1 else 2;`.

```odin
choice := switch x {
    case 1 => "icecream";
    case 2 => "coffee";
    else   => "mango";
};

area :: (s: Shape) -> f32 {
    return switch v in s {
        case .circle => Pi * v.radius * v.radius;
        case .rect   => v.w * v.h;
        case .empty  => 0;
    };
}
```

* Every case gives a value of the same type: the type that is wanted, e.g `big: i64 = switch ...`, or else the
  type of the first case.
* It must have a value for every value it switches on, so it needs an `else`, unless it handles every value of
  an enum or every variant of a union.
* Cases right after each other share the value of the last one, like in a switch statement.

The typer turns a switch into a hidden local with the value and a chain of ifs (`check_switch()`), which is
what is lowered. In a switch expression, each case stores its value (`AstSwitchArm`) in a slot that is the
value of the switch.

## Unions

A union holds one of its variants. Each variant has a name and a type, or no type:

```odin
Shape :: union {
    circle: Circle;
    rect:   struct { w, h: f32; };
    empty;                            // no value
}

a := Shape{circle: Circle{radius: 2}};
b := Shape{rect: {w: 3, h: 4}};
c := Shape.empty;
d: Shape = .empty;                    // .name when a Shape is wanted, e.g return .none;
```

The value of a variant is read with a switch. `switch v in shape` gives the value a name, with the type of
the variant in each case:

```odin
area :: (s: Shape) -> f32 {
    switch v in s {
        case .circle        { return Pi * v.radius * v.radius; }  // v: Circle
        case .rect          { return v.w * v.h; }
        case .empty         { return 0; }                         // no v, as empty has no value
    }
    return 0;
}

grow :: (s: *Shape) {
    switch v in s {                   // on a pointer, v points to the value in the union
        case .circle { v.radius *= 2; }
        else         { }
    }
}
```

* `shape.kind` is which variant a union holds: an enum with a value for each variant, in the order they are
  declared, e.g `enum { circle, rect, empty }` for `Shape`. It can be compared, switched on, stored and printed,
  but not set, as it changes when the union is given another variant. A variant can't be named `kind`.

  ```odin
  if shape.kind == .circle { ... }
  switch shape.kind {
      case .circle { ... }
      else         { ... }
  }
  ```

* A switch on a union without an `else` must handle every variant.
* In a case with more variants, e.g `case .rect` and `case .circle` on the lines right after each other, `v`
  is the union itself.
* The zero value of a union holds its first variant, with a zeroed value. So `Option<T>` below is `.none`
  until it is given a value.
* Unions can be generic, have methods and be in lists and maps like structs. They can't be compared with
  `==`, and their variants can't be read as members, e.g `shape.circle`.
* `fmt` prints a union like a literal of it, e.g `Shape{circle: Circle{radius: 2.000000}}` or `Shape.empty`, and `std/encodings/json`
  writes it as `"empty"` or `{"circle": {"radius": 2}}`.

```odin
Option :: union <T> {
    none;
    some: T;
}

Result :: union <T, E> {
    ok:  T;
    err: E;
}

find :: (xs: []int, x: int) -> Option<int> {
    for v, i in xs {
        if v == x { return Option<int>{some: i}; }
    }
    return .none;
}
```

### How a union is stored

A union is a struct (`AstStruct.is_union`) with a hidden first member `$tag`, the kind, and the variants as
the other members. The kind is an anonymous enum the parser makes from the names of the variants
(`make_union_kind()`), so its value is the index of the variant. `shape.kind` reads `$tag`. The variants all start at the same offset, after the tag, so
a union is as big as the tag and its biggest variant. The descriptor of a union for reflection has the kind
`.union`, one of the group `.struct` of `TypeKind`, and `value.variant()` of an `any` gives the variant it holds and its value (see
`docs/reflection.md`).

## Not done yet

* A name for the type of the kind, e.g `Shape.Kind`. It can be written as its enum, e.g `enum { circle, rect, empty }`
