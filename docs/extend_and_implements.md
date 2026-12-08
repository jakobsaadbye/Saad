# Methods without `method`, `extend`, and `@implements`

Implemented (see "An order to do it in" for what differs from the plan). It writes down what was agreed and what the compiler, the standard library and the tools
need for it. Three changes that belong together:

1. **Implicit self.** Inside a type, a function is a method: `length :: () -> f64 { ... }`, no `method` keyword.
2. **`extend`.** A block that adds methods to a type that is declared elsewhere, with the same syntax as inside a struct.
3. **`@implements`.** A type opts into the methods of an interface, and is checked against it. The methods of slices
   move into the interfaces `Iterable` and `Sequence`, so a type only gets them when it asks.

## 1. Methods inside a type

```odin
Vector2 :: struct {
    x, y: f64;

    length :: () -> f64 { return math.sqrt(self.x * self.x + self.y * self.y); }   // A method: self is implicit
    scale  :: * (factor: f64) { self.x *= factor; self.y *= factor; }             // A method that changes self

    @static
    zero :: () -> Vector2 { return Vector2{0, 0}; }                                // Of the type: Vector2.zero()
}

v := Vector2{3, 4};
n := v.length();
v.scale(2);
o := Vector2.zero();
```

* Inside a struct or an `extend` block, `name :: (...)` is a method. `self` is a pointer to the value, read-only.
* `name :: * (...)` is a method that changes `self`. It is today's `method *`.
* `@static` makes a function of the type, without `self`. They are rare, e.g `List.make` and `List.filled`.
* Constants and members are as before: `Max :: 10;`, `x: f64;`.

### At the top of a file

```odin
length :: method (self: Vector2) -> f64 { return math.sqrt(self.x * self.x + self.y * self.y); }
scale  :: method (self: *Vector2, factor: f64) { self.x *= factor; self.y *= factor; }
area   :: (w: f64, h: f64) -> f64 { return w * h; }                                // A function, as before
```

* `name :: method (self: T, ...)` is a method of T, as now, with the receiver named `self` by convention.
* So a method moves out of a type by adding `method` and `self` as its first parameter, and in by removing them. The
  body doesn't change, as it says `self` in both places. `* (...)` inside is `self: *T` outside.
* A method that makes a type an interface takes `self: *T`, as interfaces call methods with a pointer.

## 2. extend

```odin
// Methods for a type of another library, e.g raylib's Vector2, without the type as the first parameter of each
extend raylib.Vector2 {
    length    :: () -> f32 { return math.sqrt(self.x * self.x + self.y * self.y); }
    normalize :: * () { n := self.length(); self.x /= n; self.y /= n; }
}

extend Grid<T> {                                        // A generic type: its parameters, by position
    at :: (x: int, y: int) -> T { return self.cells[y * self.width + x]; }
}

extend Grid<T: Printable> { ... }                       // Only for Grids of a T that is Printable
extend []T { ... }                                      // Every slice, fixed array and [..]T, with self a []T
extend enumflags F { ... }                              // Every enum flags, with self an F
extend enum E { @static ... }                           // @static functions of every enum, e.g Color.names
```

* `extend Type { ... }` adds methods to the type, with the syntax of methods inside a struct: implicit `self` and `*`.
* After a generic type, the angle brackets name its own type parameters by position, each a new name, and can require
  something of them.
* The methods are the type's methods: `v.normalize()` anywhere the block is part of the program. A name that the type
  already has is an error.
* The blocks are registered with the methods of their file, so order and files don't matter.
* An `extend` block has methods and `@static` functions, e.g `extend Point { @static origin :: () -> Point { ... } }`.
  Any type can have `@static` functions this way, also `int`, `string` and enums: `extend int { @static zero :: () -> int { ... } }`
  is called as `int.zero()`
  gives `Point.origin()`. Of a generic type, e.g `extend List<T> { @static repeated :: (count: i64, value: T) -> List<T> }`,
  it is one function of the generic struct, with the block's type parameters first: `List.repeated<int>(3, 7)`,
  `List.repeated(3, 7)` or `List<int>.repeated(3, 7)`. Another library can add such functions to any struct, e.g to
  `List`; a name the struct already has is an error. Like the methods of an extend block, they are seen in its file and
  where its namespace (or file) is imported or used, and everywhere when declared next to the type or by the prelude. Members and constants are declared in the type itself.

## 3. Interfaces with methods, and @implements

```odin
Iterable :: interface <T> {
    elements :: () -> []T;                       // Required: no body

    contains :: (value: T) -> bool { ... }       // Given to the types that implement Iterable
    map      :: <U>(f: (T) -> U) -> [..]U { ... }
    filter   :: (keep: (T) -> bool) -> [..]T { ... }
    // find, reduce, some, every, countWhere, toSet, toMap, groupBy, ...
}

@implements(Iterable<T>)
Sequence :: interface <T> {                             // Positions mean something, and can change
    indexOf :: (value: T) -> int { ... }
    sort    :: * () { ... }
    reverse :: * () { ... }
    swap    :: * (i: i64, j: i64) { ... }
}

@implements(Iterable<T>)
Set :: struct <T> {
    values: [..]T;
    ...
    elements :: () -> []T { return self.values.elements(); }
    contains :: (value: T) -> bool { return self.has(value); }    // Its own wins over the one of Iterable
}

@implements(Sequence<T>)
List :: struct <T> { ... }

@implements(Sequence<Point>)                            // A type of another namespace
extend geometry.Polygon {
    elements :: () -> []Point { return self.points.elements(); }
}

@implements(Iterable<Row>)
extend dbms.Rows {}                                     // It has the methods: only the opt-in
```

The rules:

1. **Looping comes with `Iterable`.** A type with `@implements(Iterable<T>)` has `for x in c`, `print(c)`, and is passed
   where a `[]T` is wanted. The loop calls the type's own `elements()`, so it is static. Without `@implements`,
   `elements()` is a method like any other.
2. **The methods of an interface come with `@implements`.** A method of an interface with a body is given to the types
   that implement it, made for each type like a generic function, so its calls are direct. `@implements(A, B)` before a
   struct, an interface or an `extend` block means one thing everywhere: the declaration under it implements these.
3. **The type's own method wins**, over the methods of the interfaces it implements. Of two interfaces, the more
   specific one wins, e.g `Sequence` over `Iterable`.
4. **It is checked at the declaration.** A required method that is missing, or has other parameters, is an error at
   the struct or the block.
5. **An interface that implements another** requires what that one requires, gives its methods too, and is it where one
   is wanted: a `Sequence` is an `Iterable`.
6. **Slices, fixed arrays and `List<T>` are `Sequence`s** without asking, so `xs.sort()` and `list.map(...)` don't
   change.
7. **Interface values stay structural.** `total :: (xs: Iterable<int>)` takes any type with `elements()`, as now.
8. **Coherence.** An `extend` block with `@implements` is in the namespace of the type or of the interface.

What it gives:

```
set.sort()
error: Set<int> has no method 'sort'
  hint: sort is a method of Sequence, which Set doesn't implement

@implements(Iterable<T>)
Bag :: struct <T> { items: [..]T; }
error: Bag doesn't implement Iterable<T>: it has no method 'elements'
  note: Iterable requires elements :: method () -> []T
```

A collection that implements nothing is looped with `for x in c.elements()`, and `c.elements().contains(x)` shows the
scan where it is written.

## What needs to be implemented

### The parser

1. **Implicit self without `method`.** Inside a struct (`parse_struct`), a declaration `name :: (...)` or
   `name :: <T>(...)` is a method: it goes through `add_implicit_self()` like a `method` does today. `name :: * (...)`
   is a method with a mutable `self`.
2. **`@static`** on a function inside a struct or `extend` block keeps it a function of the type, as functions inside
   structs are today.
3. **`method` inside a type** stays accepted for a while, so code can be moved over. Then it is an error inside a type, with a hint: `inside a type, a function is a method: remove 'method'`.
4. **`extend Type { ... }` at the top of a file**, with `Type` maybe dotted (`raylib.Vector2`) and maybe generic
   (`Grid<T>`, `Grid<T: Printable>`). Its body is parsed like the body of a struct, without members, and its methods
   get `self` of the type.
5. **`@implements(...)`** as a known attribute, with types as its arguments (other attributes take values), before a
   struct, an interface or an `extend` block.
6. **Methods with bodies in an interface.** Today a body is an error there (`docs/interfaces.md`); it becomes a method
   that the interface gives.
7. `extend` becomes a keyword. No code of the repository uses it as a name.

### The typer

1. **Registering `extend` blocks** in `register_methods_early()`, with the methods of structs: the methods go to the
   struct (or the method holder of a primitive or an enum, `method_holder_of()`), and a name the type has already is
   an error. For a generic type, the methods go to the generic struct, like generic methods declared outside it.
2. **The implementations of a type**: what `@implements` names, on the struct and on its `extend` blocks, with the
   interfaces they implement in turn. Checked with `interface_mismatch()`, which runs at the declaration instead of
   where a value is converted, and with an error that points at the attribute.
3. **Methods of interfaces.** When `x.name()` finds no method of the type, the methods of the interfaces it implements
   are looked for, the more specific first. Such a method is made for the type like a generic method on slices is today
   (`register_slice_method()`, `rewrite_slice_method_call()`), with `self` of the type.
4. **Slices, arrays and List** implement `Sequence` without an attribute. Today the methods on slices are given to any
   struct with `elements()` (`rewrite_slice_method_call()`). That stops: a struct gets them only through
   `@implements`. The error for one it doesn't get names the interface (above).
5. **Coherence** of `extend` blocks with `@implements`.
6. **An interface as an interface:** a `Sequence` value where an `Iterable` is wanted, as `@implements` between
   interfaces says it is one (today "one interface as another" isn't supported).

### The standard library

1. `Iterable` and `Sequence` with the methods of `std/prelude/slices.sd`, read-only ones in `Iterable` (`contains`,
   `find`, `map`, `filter`, `reduce`, `some`, `every`, `countWhere`, `unique`, `toList`, `toSet`, `toMap`,
   `groupBy`, ...) and the ones that depend on positions in `Sequence` (`indexOf`, `sort`, `sorted`, `sortBy`,
   `isSorted`, `reverse`, `swap`, `slice`, ...). The interfaces live where the collections are, so `toSet` and `toMap` can
   stay with `Set` and `Map` instead of being split off from the other methods as now.
2. `@implements(Sequence<T>)` on `List`, `@implements(Iterable<T>)` on `Set` and `Map`. `Map` drops its own `sortBy`,
   `reverse` and `swap`, which are there so the methods on slices don't reorder its entries, or keeps them as its own.
3. The other collections choose: `PriorityQueue`, the rows of `dbms`, `bytes.Buffer`, ...
4. The functions inside structs that are static become `@static`, e.g `List.make` and `List.filled`.

### The tools

1. **The language server:**
   * completion lists a type's own methods, then those of the interfaces it implements, told apart, with the interface
     named;
   * hover on a method says where it comes from, e.g `contains, of Iterable`;
   * go to definition goes into an `extend` block or an interface;
   * the outline shows `extend` blocks under their type;
   * a quick fix in VS Code on a type with `@implements(...)` that is missing methods: it writes the missing required
     methods of the interfaces into the struct or block, with their signatures and an empty body.
2. **The docs:** `docs/interfaces.md`, `docs/collections.md` and the examples (`examples/10_methods.sd`,
   `examples/21_interfaces.sd`), and the tutorial gets a lesson on `extend`.

### Tests

* Implicit self, `*`, `@static`, and `method` inside a type with the hint.
* `extend` of a struct, a generic struct with and without a requirement, a primitive, an enum and a type of another
  namespace, and the error for a name the type has.
* `@implements` on a struct, an interface and an `extend` block: given methods, the type's own winning, the more
  specific interface winning, the check at the declaration, `set.sort()` with its hint, coherence, and a `Sequence` as
  an `Iterable`.
* That slices, arrays and lists keep every method, and that a struct with `elements()` alone has neither `for x in c` nor `map`.

## An order to do it in

1. Implicit self, `*` and `@static` inside structs, with `method` still accepted. **Done**: the code of the
   repository is written that way (`tests/implicit_self.sd`).
2. `extend` blocks without `@implements`. **Done** (`tests/extend.sd`): an extend block's methods are methods declared
   outside the type, with `self: *Type` and the block's type parameters added by the parser.
3. Methods with bodies in interfaces, `@implements` on structs and `extend` blocks, and the check at the declaration.
   **Done** (`tests/implements.sd`): a method with a body is made for each type that asks for it, with `self: *Self`.
4. `Iterable` and `Sequence` in the prelude: the methods of slices move into them, and only implementers get them.
   **Done**: the methods are written in `Iterable` and `Sequence` (`std/prelude/collections/interfaces.sd`) on
   `self.elements()`. Slices get them in user space, in `std/prelude/slices.sd`:
   `@implements(Sequence<T>) extend []T { elements :: () -> []T { return self; } }`, and so any library can add methods
   to slices with `extend []T { ... }`. `List` is a `Sequence`; `Set`, `Map` and `PriorityQueue` are `Iterable`s
   (`tests/iterable_only.sd`).
5. `@implements` between interfaces, and an interface as another. **Done** (`tests/interface_inheritance.sd`): a value
   of an interface is one of an interface it implements when that one's required methods come first, in order, so the
   table is shared.
6. The language server, with the quick fix that implements the methods of an interface, then `method` inside a type
   becomes an error. **Done**: completion lists the methods an interface gives, with the interface named; hover says
   `greet, of Named`; the quick fix "Implement the missing methods" writes the required methods with an empty body.
   The outline shows the methods of an `extend` block on their own, not under their type.

Each step works and can be merged on its own.

## Open

* `extend Grid<T> { ... }`, or the shorter `Grid<T> { ... }` under the attribute.
* The names and the layers: `Iterable` and `Sequence`, and if `Growable` (`add`) and `Keyed` (`set`) carry methods too.
* `* (...)` or `@mutating` for a method that changes `self`. `* (...)` is the plan, as the short form of `self: *T`.
* If top-level `name :: method (self: T)` stays next to `extend`, or `extend` replaces it. The plan keeps both: one
  method on a type, e.g `hash :: method (self: u8)` of the prelude, needs no block.
