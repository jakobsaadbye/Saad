# Enums

```odin
Status :: enum { open, closed, locked }          // 0, 1, 2
Level  :: enum { low = 10, mid, high = 50 }       // 10, 11, 50

s := Status.open;
if s == .closed { ... }                           // the enum comes from the other side
print("% of %", s, Status.count);                 // .open of 3. Status.names and Status.values too
```

* **What every enum has** is library code, in `extend enum E { ... }` of `std/prelude/any.sd`, with `E` the enum:
  the constants `count`, `names` and `values`, and the static function `from(n)`. A constant there is made while
  compiling, once for each enum, so `Status.names` is a constant and `[Status.count]int` is an array. Your own
  `extend enum E` adds more, e.g `first :: E.type.values[0].name;` gives `Status.first`, and
  `@static biggest :: () -> i64 { ... }` gives `Status.biggest()`. A value of the enum with the same name, e.g `count`,
  comes first.

* A value without its enum, e.g `.open`, takes the enum that is wanted where it is written: the other side of `==`,
  the type of a variable or a parameter, a `case`, a `return`.
* An enum value is cast to a number with `as`, e.g `s as int`. Arithmetic on enums is an error.
* **An enum always holds one of its values.** A number is cast to an enum with `as`, e.g `n as Status`, which throws a
  `Panic` when the number isn't one of its values, e.g `7 isn't a value of Status`. A number written in the program is
  checked when it is compiled, so `7 as Status` is an error. For a number that might not be one, e.g read from a file,
  `Status.from(n)` gives a `?Status`: the value, or empty, e.g `Status.from(n) ?? .open`. `json` and `dbms` check the
  values they read too, so the only way around it is memory written by hand, e.g with `mem.copy` or from C.

  ```odin
  s := n as Status;                 // a Panic when n isn't 0, 1 or 2
  t := Status.from(n) ?? .open;     // .open when it isn't
  ```

  For an enumflags, a number is any combination of its flags, e.g `5 as Options` for the first and the third. The check
  is one compare for values that follow each other, e.g 0, 1, 2, and a compare per value otherwise.
  `saad build --unchecked` leaves it out, like the bounds checks (`emit_enum_value_check()` in `ir_lower.c`).
* **The first value is the default of an enum without 0.** A variable, a struct member, an element of a fixed array, a
  global, `new(T)` and a member that JSON doesn't give start with zero, which isn't a value of e.g
  `Status :: enum { ok = 200, notFound = 404 }`. Such an enum starts with its first value instead, so order its values
  with the default first. An enum that has 0 starts with it as before, and an enumflags with no flags. It costs nothing
  for those, and a store of the value otherwise (`enum_default_value()` in `ir_lower.c`).

  ```odin
  Reply :: struct { status: Status; body: string; }
  r: Reply;                                        // r.status is .ok
  ```

* **A switch that handles every value** throws a `Panic` when the enum holds none of them, e.g
  `9 isn't a value of Status`, instead of running no case. Only memory written by hand can make such a value. The
  compiler gives the switch an `else` that calls `panicEnumSwitch` of the prelude (`add_enum_switch_else()` in
  `typer.c`). An `else` of the program's own takes such a value as before, and a switch on an enumflags has none.

## Flags

An `enumflags` is a set of options in one value, instead of an `int` whose bits are only known by comment. It used to be
written `enum flags`, which still works with a warning:

```odin
Options :: enumflags { verbose, color, quiet }    // 1, 2, 4

o := Options.verbose | .color;
o |= .quiet;                                       // set
o &= ~.verbose;                                    // clear
o ^= .color;                                       // toggle

o.has(.quiet)                                      // all of these are set, e.g o.has(.quiet | .color)
o.hasAny(.verbose | .color)                        // any of them is set
o.with(.verbose)                                   // new flags with these set
o.without(.quiet)                                  // new flags without these
o.isEmpty()                                        // none is set

print("%", o);                                     // .color | .quiet
```

* The values are the bits 1, 2, 4, 8, ... A value can be given, e.g `none = 0` or `all = 7`, and the next value is
  the next bit that no value before has.
* `|`, `&`, `^` and `~` work on two flags of the same enumflags, and give flags of it. On a plain enum they are an
  error. `|=`, `&=` and `^=` set, clear and toggle.
* `fmt` writes the flags that are set, e.g `.verbose | .quiet`, a value with a name of its own by its name, e.g
  `.all`, and no flags as `0`. `json` writes them as a list of names, e.g `["verbose", "quiet"]`, and reads such a list
  (or a single name, or the number).
* The methods are declared in the prelude with `extend enumflags F { ... }` (in `std/prelude/runtime.sd`), which adds
  methods to every enum flags, with `self` an `F`; an enum can declare a method of the same name instead.
* The runtime's own `Type.flags` is an enumflags: `type.flags.has(.isOptional)`.

## Precedence

`|`, `^` and `&` bind tighter than the comparisons, like in Rust and Go and unlike C: `x & 1 == 0` is `(x & 1) == 0`,
and `o == .verbose | .color` compares `o` with both flags.

## default

`default` is the value a variable of a type starts with, e.g `0`, `null`, an empty string, the first value of an enum without
0, an optional that is empty, or a struct with the default values of its members. Its type comes from where it is written,
like `.red` and `null`:

```odin
findPost :: (id: PostId) -> (Post, error) {
    if id < 0 { return default, errors.make("no post %", id); }   // instead of Post{}
    ...
}

status = default;                  // .ok of Status :: enum { ok = 200, notFound = 404 }
if status == default { ... }       // == and != take the type of the other side
takes(default, default);           // the types of the parameters
first :: <T>(xs: []T) -> (T, error) { if xs.count == 0 { return default, errors.make("empty"); } ... }
```

* Without a type from where it is written, e.g `x := default;`, it is an error with a hint.
* It is known when compiling, so a global can start with it, e.g `status: Status = default;`.
* It is lowered like a variable declared without a value (`emit_default_init()` in `ir_lower.c`), so it is the same value.


* **Kind enums** give a value a subtype, e.g `binary: Binary`, and name groups of values, e.g `expr: Expr { ... }`, so that checking `x.kind` gives `x` its type. See [kind enums](kind_enums.md).
