# Compile-time execution

**Status:** `eval ...` works for any value and any code (steps 1 and 2 below). The rest is a design. `#if` (see
`docs/compile_time_if.md`) was the first compile-time feature.

The compile-time built-ins are written like calls, so it is plain where the compiler does something while compiling.
One rule decides how each is spelled:

* **A keyword computes a value:** `eval expr` runs code while compiling and is its value, like any expression.
* **Keywords for the rest:** `insertcode ...` adds code, and `eval ...` where a type is written makes a type from a
  value. Only `#if`, which picks the code that is compiled at all, keeps a `#`.

The goal: any Saad code can run while the program is compiled, can treat types as values, and can produce code. With
that, things the compiler does by hand today become library code: the default `hash` of a struct, `count`, `names` and
`values` of an enum, the text of an `assert`'s condition, the check of a format string, the lazy right side of `??`.

```odin
// A table computed while compiling, stored in the program's data
SIN_TABLE :: eval makeSinTable(256);

// Code made from a type: the hash of each member, combined
hashOf :: (#T: Type) -> string {
    sb := newStringBuilder();
    sb.append("h: u64 = 0;\n");
    for m in T.asStruct().members {
        sb.append("h = hashCombine(h, self.%.hash());\n", m.name);
    }
    sb.append("return h;");
    return sb.toString();
}

Hashable :: interface {
    hash :: () -> u64 { insertcode eval hashOf(Self); }
}
```

## The pieces

Five features, each useful by itself, in the order they can be built:

| Feature | What it gives | Written |
| --- | --- | --- |
| `eval` | Calls code while compiling, and keeps its result as a constant | `N :: eval f(x);`, `eval { ... }` |
| Types as values | A type name where a value is wanted is its descriptor, a `*Type`, also while compiling | `t := Vector2;`, `T.asStruct().members` |
| Compile-time parameters | A parameter whose value is known while compiling: the function is made for each value, like a generic for each type | `(#n: int)`, `(#T: Type)` |
| `insertcode` | Code from a string (later from a `Code` value) where it is written | `insertcode "x := 1;";` |
| `Code` values | Code as a value: a parameter that takes code, not its value | `(b: Code<T>)`, `insertcode b` |

## 1. `eval`

`eval expr` runs `expr` while compiling. Its value becomes a constant of the program, as if it was written there.
`eval` binds like a unary operator, e.g `-`: `eval fib(15) + 1` is `(eval fib(15)) + 1`, and `eval (a + b)` evaluates
the sum. `eval { ... }` runs a block.

```odin
SIN_TABLE :: eval makeSinTable(256);         // [256]f32 in the data of the program
VERSION   :: eval readFile("VERSION").trim(); // a string read at build time
PRIMES    :: eval primesBelow(1000);         // [..]int: a slice of the data

makeSinTable :: (#n: int) -> [n]f32 {
    table: [n]f32;
    for i in 0..n { table[i] = sin(i as f32 / n * TAU); }
    return table;
}
```

* **Where:** wherever a constant can be: the value of a `::` declaration, a default value of a parameter, the size of
  an array, a case of a `switch`, an argument for a compile-time parameter.
* **Its value:** any value. A number, a `bool` or a string becomes a literal, so it also works as the size of an array
  or a case of a `switch`. Any other value (a struct, a fixed array, a slice, a list, a map, a pointer, an optional, a
  union, a function, an interface value) is copied out of the interpreter with everything it points to, by its type,
  into the data of the program. So an `eval` can build a list of strings or a linked list on the heap and return it:

  ```odin
  NAMES :: eval loadNames("names.txt");   // [..]string, its strings and its elements in the data
  ```

  * A pointer to a variable, a function, the descriptor of a type or the table of an interface points to the same in
    the program.
  * A pointer to memory that doesn't last, e.g to a local variable of the `eval`, is an error.
  * The value is in data the program can write to. A list from an `eval` can grow and be freed as usual: its allocator
    is `RunData` (`std/prelude/allocator.sd`), which copies it to the heap when it grows. Changing an element of a
    copy changes the constant, like for a slice.
* **`eval ...` at the top of a file**, e.g `eval checkTables();`, runs for what it does: checks, writing a generated
  file, printing during the build. `eval { ... }` runs a block, at the top of a file or in a function. Its errors are
  errors of the build.
* **What it can call:** any function of the program and the standard library, also generic ones, also methods. A
  `eval` can't use the global variables of the program as they are when it runs: it starts with their initial values.
* **Foreign functions:** any C function, e.g `printf`, `fopen` or `system`, called directly by the compiler. A function
  of a library, e.g in `extern "libraylib.so" { ... }`, loads the library while compiling. A function that can't be
  found is an error when it is called.
* **Files:** a relative path is from the folder of the main file, where the compiler works.
* **Errors:** a `panic`, a failed `assert` or an error an `eval` throws is a compile error at the `eval`, with the stack
  of the calls that were running. An `eval` that runs longer than a limit (10 s by default, `--run-timeout`) stops with
  an error, also in the language server.
* **Order:** an `eval` is run when its value is needed, after the declarations it uses are checked. An `eval` that needs
  its own value, e.g `A :: eval f();` where `f` uses `A`, is an error that shows the cycle.

### How it runs

The IR (`src/ir.h`) was made for this: it is the input of every backend, "later ... the compile-time interpreter".
`eval` is an interpreter of the IR, `src/ir_interp.c`:

* The functions an `eval` calls are lowered to IR when it needs them, the same lowering the backends get, so a function
  does the same while compiling and when the program runs.
* Memory is one block of the interpreter, laid out like the target (sizes, alignment and pointers of x64), so the
  result can be copied into the data of the program as it is, and a cross build computes what the target would.
* A function is translated once, the first time it is called, into operations of the interpreter: typed (e.g an add
  of `i64` and one of `i32`), with their registers, constants and offsets worked out, so an operation doesn't look at
  the IR. A local whose address isn't taken is a register, a load and a store of it are none, a compare and its branch
  are one operation, and an address plus an offset is folded into the load. Each operation jumps to the next one's code
  (labels as values; a `switch` with MSVC). The registers of a call are on a stack of the interpreter and aren't
  zeroed: the IR writes a value before it reads it, as in a native frame.
* Before that, small functions (up to 48 instructions) are put in where they are called, and a local that is written
  once is forwarded to its loads, so `call.names[i]` is a few operations and not a call. A 16 byte local, e.g a string,
  that is only used by its halves becomes two registers. An add with the check of overflow is one operation, a compare
  of two strings is one, and only a jump back (a loop) counts the steps.
* An `eval` runs as long as it takes, like a program: a build of a game that runs in an `eval` runs the game, and Ctrl+C
  stops it. Only the language server (`saad index` and `saad complete`) stops an `eval` after about 4 billion steps
  (some seconds), with an error, so an `eval` that doesn't end doesn't hang the editor.
* Fast enough for tables, code generation and the checks of calls; a JIT through the x64 backend is a later option, not
  a requirement.
* A call of a C function is made by the compiler itself (no libffi), as System V does on Linux and macOS: the integers
  and pointers go in their registers, the floats in theirs, and the rest on the stack. A struct passed or returned by
  value, e.g `Color`, `Vector2` or `Texture` of raylib, goes in registers by what is in it when it is up to 16 bytes,
  else on the stack. The library of an extern block is loaded the first time, e.g `extern "raylib.dll"` is
  `libraylib.so` there. Floats and structs by value on Windows are an error for now.
* The blocks of memory that `malloc`, `realloc` and `mmap` give are kept track of, so a pointer of the value can be
  followed into the block it points into.

## 2. Types as values

The descriptors of reflection (`std/prelude/runtime.sd`, `docs/reflection.md`) are the values of types: a `*Type` has
the kind, size, members, attributes and enum values of a type. A program has them when it runs, through `typeInfo<T>()`
and `any`. Two things are new: a type name where a value is wanted is its descriptor, and descriptors exist while
compiling.

```odin
t := Vector2;                           // the same as typeInfo<Vector2>(): a *Type
t.size;                                 // 8
for m in t.asStruct().members { ... }   // name, type, offset, attributes of each member
t.is<Vector2>();                        // true
```

**`::` and `:=`, like numbers.** `N :: 5;` is known while compiling, so `[N]int` works; `n := 5;` is a variable, so
`[n]int` doesn't. Types are the same:

```odin
T :: User;              // known while compiling: it is the type
T.make("a");            // its static functions
x: T = T{name: "b"};    // a type, and a struct literal
T.type.members;         // its descriptor

t := User;              // a *Type variable: only known when the program runs, so it is only the descriptor
t.name; t.size; t.asStruct();
t.make("a");            // error: 't' could hold any type. The hint says to write 'T :: User;'
```

**`T.type`** is the descriptor of any type that is named: a `*TypeStruct` of a struct, a `*TypeEnum` of an enum, else a
`*Type`. So `User.type.members`, `Color.type.values`, `int.type.size`. A field named `type` doesn't clash with it:
`m.type` is the field of a value, `StructMember.type` the descriptor of the type.

**Static functions of every type.** Next to `User.make()`, an `extend` block gives any type `@static` functions, also
`int`, `string` and enums:

```odin
extend int   { @static parse :: (s: string) -> int { ... } }
extend Color { @static first :: () -> Color { return .red; } }

int.parse("42");
Color.first();
```

* **A value as a type:** `eval expr` where a type is written runs `expr` while compiling and uses the `*Type` it gives
  as the type:

  ```odin
  pick :: (big: bool) -> *Type {
      if big { return typeInfo<[4096]u8>(); }
      return typeInfo<[256]u8>();
  }

  buffer: eval pick(BIG);                  // a [4096]u8 when BIG
  Index :: eval if BIG then i64 else i32;  // a type picked while compiling: i: Index = 5;
  Index.size;                              // 8: as a value, Index is its *Type
  ```

  A value that isn't a `*Type` (or a `*TypeStruct`, `*TypeEnum`, ...) is an error, and so is a null one.
* **`typeof(x)`** is the type of `x`. Where a type is written it is that type, and as a value it is its `*Type`:

  ```odin
  copy: typeof(value) = value;   // also in a generic function
  typeof(x) == int;              // compare types
  typeof(x).name;                // "int", the name
  typeof(User) == User;          // of a type name, the type itself

  describe :: <T>(value: T) -> string {
      return switch typeof(value) {   // a switch on types
          case int    => "a number";
          case User   => "a user";
          else        => "something else";
      };
  }
  ```

* `*Type` values are compared with `==` (one descriptor per type); a `switch` on them is a `switch` on types.
* While compiling, a `*Type` points to the compiler's own type, so a type made with `eval` and `insertcode` see exactly the type the
  program has. When the program runs, it is the descriptor it has today.

## 3. Compile-time parameters

A parameter written `#name: T` takes a value that is known while compiling. The function is made for each value it is
called with, like a generic function is made for each type. In its body, the parameter is a constant.

```odin
repeat :: (#n: int, s: string) -> string { ... }       // repeat(3, "ab"): a function made for 3
Matrix :: struct (#R: int, #C: int) { cells: [R * C]f32; }
identity :: (#N: int) -> Matrix(N, N) { ... }
```

* `#T: Type` is a type parameter (`Type` there means "a type"; in the body, `T` is the type, and its descriptor where a
  value is wanted): `max :: <T>(a: T, b: T) -> T` is the same as `max :: (#T: Type, a: T, b: T) -> T`
  with `T` inferred. `<T>` stays as the short way to write it; the compiler has one kind of thing to make instances of.
* An argument for it must be known while compiling: a constant, or an `eval`.
* `Self` in an interface's method with a body is a compile-time parameter of the method, so `eval hashOf(Self)` runs
  once for each type that implements the interface.

## 4. `insertcode`

`insertcode expr` puts code where it is written. `expr` is a string known while compiling (usually an `eval ...`). It is
parsed as statements in a function, as declarations at the top of a file or inside a struct, or as an expression where
one is wanted.

```odin
Color :: enum { red, green, blue }

// count, names and values of an enum, as library code instead of the compiler's
extend enum E {
    count :: E.type.values.count;         // a read of the descriptor is a constant
    names :: eval enumNames<E>();         // []string, made while compiling
}

// A struct's own toJson, written from its members
extend User {
    toJson :: () -> string { insertcode eval jsonWriter(User); }
}
```

* The inserted code is checked where it is inserted, with the names seen there, like code written there. An error in
  it shows the generated code, with the place of the `insertcode` and of the `eval` that made it.
* **Today** (see the steps below): statements in a function and an expression, e.g
  `answer := insertcode "total + 2";`. A function whose body is an `insertcode` that returns needs no other return.
  Lesson 32 (`examples/32_insert.sd`) writes a `describe` method from the members of a struct.
* **All generated code is in one file you can read:** a build writes every `insertcode` to `build/generated.sd`. Above
  each piece is a comment with where it came from: the file and line of the `insertcode`, its function, and the `eval` that
  made it. An error in inserted code points into `generated.sd` (which an editor opens like any file), with a note at
  the `insertcode`. The debug information does the same, so a debugger steps through the generated code.
  Pieces are grouped by file, sorted by line, and each ends with `// End of insertcode at file:line`. Each piece is
  compiled where its `insertcode` is written, in that scope, so two pieces may declare the same local names.
* **At the top of a file:** `insertcode eval ...;` outside a function may insert declarations (functions, constants,
  structs, `extend` blocks). They belong to that file and its namespace, as if written there.
* **In an editor:** the language server doesn't run `insertcode` (that would be slow). It reads the pieces of the last
  build from `build/generated.sd`: names they declare are known, hover on `insertcode` shows its code, and go to
  definition jumps to it. Before the first build, an `insertcode` is left out without an error.

  ```odin
  // Generated by insertcode at src/user.sd:14 in User.toJson
  // from eval jsonWriter(User) at src/user.sd:14
  sb := newStringBuilder();
  ...
  ```
* **Done:** `extend enum E { ... }` (like `extend enumflags F`) gives constants and `@static` functions to every enum,
  with `E` the enum. `count`, `names` and `values` are constants (`count :: E.type.values.count;`), made while
  compiling once for each enum, so `[Color.count]int` is an array. `from(n)` is a `@static` function, called as
  `Color.from(n)`. The compiler's code for them is gone. See [enums](enums.md).
* **Done:** a read of a type's descriptor is a constant where one is wanted, e.g `N :: Color.type.values.count;`,
  `[User.type.members.count]int` or `Color.type.values[1].name`. It runs while compiling, as if written with `eval`.

## 5. `Code` values

A parameter of type `Code<T>` or `Code` takes the code of its argument instead of its value. The function is put in where
it is called, and `insertcode name` puts the code in, so it runs there as often as the function wants: zero times, once,
or in a loop. The code keeps the names of where it was written.

```odin
// b only runs when a is empty
orElse :: <T>(a: ?T, b: Code<T>) -> T {
    if a.hasValue() { return a.value(); }
    return insertcode b;
}

// The text of any code and its value
dbg :: (x: Code) { print("% = %", x.text, insertcode x); }

// Runs the work between two readings of the clock
measure :: (name: string, work: Code) {
    start := now();
    insertcode work;
    print("% took %", name, now() - start);
}

measure("load", loadAssets());
dbg(xs.count * 2);   // xs.count * 2 = 6
```

* `Code<T>`: an expression of type `T`, checked as one where it is written, so an error points at the caller. `T` may be
  a type parameter, which the argument gives, e.g `orElse(age, 0)`.
* `Code`: any expression, of any type. `c.type` is its type.
* `c.text` is the text it was written with, a constant. `c.text` and `c.type` are constants.
* The function is copied for each call and put in there (like an inline function), so the inserted code uses the
  locals of the caller and runs at full speed. A `return` in the function gives the value of the call.
* The code of an argument keeps its meaning: its names are of where it was written, even when the function has a local
  of the same name.
* The code is an expression, like any argument. A block of statements isn't one: a function that wants a scope around
  the code puts its `insertcode` in a block of its own.
* It works in methods, generic structs and `eval`. Arguments are given by place or by name, and a parameter may have a
  default value, e.g `message := ""` (not a `Code` one). For now it has no variadic parameter and gives at most one
  value. Being copied into each call, it isn't a value: `f := assert;` is an error.
* Read as a value, a `Code` parameter is an `*ast.Code`, the tree of its code, from the namespace `ast` of the prelude
  (`std/prelude/ast.sd`). There is a struct for each kind of node: `Identifier`, `Literal`, `BinaryExpr`, `UnaryExpr`,
  `FunctionCall`, and `Expr` for an expression without a node of its own yet, e.g a struct literal. A member `a.b` and
  an index `a[i]` are a `BinaryExpr` with the op `.member` and `.index`. The op of a `BinaryExpr` is an
  `ast.BinaryOperator`, e.g `.add`, and of a `UnaryExpr` an `ast.UnaryOperator`, e.g `.not`, and `op.text()` is how it
  is written, e.g `"+"`. Every node embeds an `ast.Code`, its head of `kind` (an
  `ast.AstKind`), `type` and `text` (`@embed head: Code;`), so a node is an `*ast.Code` where one is wanted, e.g
  `compiler.error(call, ...)`, and a check of its kind gives it the struct of its kind, e.g `c.kind == .binary` makes
  `c` an `*ast.BinaryExpr` (`AstKind :: enum: Code { binary: BinaryExpr, ... }`, see `docs/kind_enums.md`). `Code` alone is the type of a parameter that takes
  the code of the argument.

```
explain :: (c: Code<bool>) -> string {
    if insertcode c { return ""; }
    if c.kind == .binary { return sprint("% % %", c.left.text, c.op.text(), c.right.text); }   // c is an *ast.BinaryExpr
    return c.text;
}
```

* A lambda in the code, e.g the argument of `where :: <T>(c: Code<(T) -> bool>)`, is an `ast.Function` (with `isLambda`): an `Identifier` of one of its parameters has its index in `parameter` (else -1), and each part that
  doesn't use the parameters is an `ast.Value`, whose `value()` computes it when it is called, e.g `minAge` in
  `u => u.age >= minAge`. The lambda is a closure (`docs/closures.md`), so `insertcode c` gives a function that runs
  it. A struct literal in it is an `ast.StructLiteral`. `Code<(T) -> U>` takes the types of the lambda's parameters
  from `T`, and its result binds `U`.

### What is known while compiling

The tree of the code is known while compiling, and so are the parts of it: `c`, a member that is a part, e.g `b.left`,
`b.right`, `u.operand`, `call.callee` or `call.args[0]`, a cast of one e.g `c as *ast.BinaryExpr`, and a local given
one, e.g `b := c;` (which can't be assigned to).

* `kind`, `op`, `text`, `name` and `type` of a known part are constants, and so is `call.args.count`. Reading a member
  that its kind doesn't have, e.g the `left` of an identifier, is an error.
* A local given one of them is known too: `op := b.op;` is a known `ast.BinaryOperator`, and `isComparison := op == .equal || op == .less;`
  a known bool, which an `if` folds. They are constants where they are read, and can't be assigned to.
* `for arg in call.args { ... }` of a known call puts the body in for each argument, with `arg` the argument as a known
  part, so `insertcode arg` works. It isn't a loop of the program: it has no index, and no `break` or `continue`.
* An `if` whose condition compares them with literals, e.g `c.kind == .binary`, `b.op == .less` or `b.text == "x"`, with `&&`, `||` and
  `!`, is folded: only the branch that runs is checked and compiled. An `if` like that which returns leaves out the rest
  of its block, so `if c.kind != .binary { return ...; }` guards what comes after it. An `if` of anything else, e.g
  `if true`, is an `if` like any other.
* `insertcode b.left` puts the part in, which was checked where it was written. A number in it, or a constant without
  a type, has the type of the other side of its comparison, e.g the `3` of `xs.count == 3` is an `int` like `xs.count`.
* Read as a value, a known part is the `*ast.Code` of it, made where it is read, so a function only pays for a tree
  that it hands on.

`assert` is library code made of it (`std/prelude/assert.sd`): a comparison's sides are worked out once, and given to
the `Panic` with the text of the condition:

```
assert :: (condition: Code<bool>, message := "") {
    if condition.kind == .binary {
        b := condition;   // an *ast.BinaryExpr, as its kind is .binary
        isComparison := b.op == .equal || b.op == .less || ...;
        if isComparison && b.left.text != "null" && b.right.text != "null" {
            left  := insertcode b.left;
            right := insertcode b.right;
            ok := false;
            if b.op == .equal { ok = left == right; }
            else if b.op == .less { ok = left < right; }
            ...
            if !ok { assertFailed(message, condition.text, left, right); }
            return;
        }
    }
    if !insertcode condition { assertFailed(message, condition.text); }
}
```

* dbms takes its lambdas as `Code<F>` and makes SQL of their trees when the query runs; `Expr<F>` is gone. A call in
  such a lambda that gives a value and an error is its value, e.g `p.author()` of `p => p.author().name`, as the tree
  is made into SQL. A lambda that uses that can't be run with `insertcode`.
* Next: statement nodes. dbms keeps making its SQL when the query runs, to keep compile times small.

### Reporting like the compiler

`compiler.error`, `compiler.warning`, `compiler.info` and `compiler.hint` (`std/prelude/compiler.sd`) report like the
compiler does. An error fails the build. Each takes where, a format and its values, e.g

```
divide :: (a: Code<int>, b: Code<int>) -> int {
    if b.text == "0" { compiler.error(b, "% is divided by zero", a.text); }
    return (insertcode a) / (insertcode b);
}

x := divide(n, 0);   // error: n is divided by zero, at the 0
```

* In a copy of a function with `Code` parameters, a report that is reached while compiling is reported then: one in a
  folded `if`, or not in an `if` at all. One in an `if`, a loop or a switch that runs in the program is an error. Where
  is a known part, e.g `b`, or `null` for the call. The format and its values are literals or what is known of a
  `Code`, e.g `b.text`, or a known part, which is its text. A warning, info or hint isn't a part of the program.
* In `eval`, a report is at the `eval`, with the values that the eval worked out, e.g
  `SIZE :: eval tableSize(-1);` where `tableSize` calls `compiler.error(null, "a table can't have % rows", rows)`.
  The interpreter takes `compiler.reportInEval` in place of the program (`src/ir_interp.c`).
* A program has no compiler to report to: a report that runs in it panics.

### Checks of calls: `@compiler.CheckCalls`

A function with the attribute `@compiler.CheckCalls(check)` has its check run while compiling, at each call of it, once
the function with the call is checked. The check gets the tree of the call and reports like above, e.g

```
positive :: (call: *ast.FunctionCall) {
    for arg in call.args {
        if arg.kind == .unary && arg.op == .negate { compiler.error(arg, "% isn't positive", arg.text); }
    }
}

@compiler.CheckCalls(positive)
root :: (x: int) -> int { ... }

y := root(-4);   // error: -4 isn't positive, at the -4
```

* `call.args` are the arguments as they are written, in the order of the parameters, and `call.names` the parameter of
  each, e.g `"format"`. `call.variadic` is the variadic parameter, e.g `"args"`. A spread `...values` is a
  `UnaryExpr` with the op `.spread`, and an `Identifier` of a constant has its value in `constant`, e.g of
  `LINE :: "% of %";`.
* The function doesn't change: it is one function, compiled once. The check only reports.
* The check runs in the interpreter of `eval`, so it can do what an `eval` can, and it keeps its globals from one call
  to the next. The tree is new at each call, in the memory of the interpreter, so it can be changed, e.g
  `call.args.add(...)`. An error in the check or a panic fails the call, with the message, and so does a check that runs too long in the
  editor.
* The check is a function declared with `::`, not a lambda, and not generic, like each function in an attribute of
  `compiler.sd`. Those attributes are for compiling: they aren't in `attributedFunctions()` of the program, and a
  generic function can have them.

#### An attribute that names the check: `@fmt.FormatLike`

`@compiler.CheckCalls` can be given to an attribute struct, so a library names what its check is about and the
functions take that name. `fmt` does this for its format check:

```
// std/fmt/check.sd
@compiler.CheckCalls(checkFormat)
@attribute
FormatLike :: struct {}

// std/fmt/print.sd
@FormatLike
print :: (format: string, args: ...any, newline := true) { ... }

// a program
@fmt.FormatLike
log :: (format: string, args: ...any) { ... }
```

An attribute struct with an attribute of the compiler on it is for compiling too, so `FormatLike` isn't in
`attributedFunctions()`.

### The tree of a checked function: `compiler.functionChecked`

`CheckCalls` is library code. What the compiler does is general: when a function is checked and it calls functions that
have attributes, the compiler exports the typed tree of the function once, into the memory of the interpreter, and
gives it to `compiler.functionChecked` (`std/prelude/compiler.sd`). That function runs the check of each `CheckCalls`:

```
functionChecked :: (function: *ast.Function) {
    for call in function.calls {
        for attribute in call.attributes {
            if attribute.type == typeInfo<CheckCalls>() { reportAt(call); (attribute.data as *CheckCalls).check(call); }
            else if attribute.type.kind == .struct {
                // e.g fmt.FormatLike: the CheckCalls of the attribute struct
                for meta in (attribute.type as *TypeStruct).attributes { ... the same for meta ... }
            }
        }
    }
}
```

* `function.body` is a `Block` of its statements. An expression statement is its expression, and another statement is
  a `Statement` with its text and `parts`: its expressions and blocks in the order they are written, e.g the condition
  and the blocks of an `if`. Of a known `if`, only the block that runs is in it, and of a loop over the arguments of a
  known call, the copies of its body.
* `function.calls` are the calls of functions with attributes in it, which are nodes of its body, and each has
  `attributes`, the attribute values of the function it calls, as `any`. A call in an expression that has no node of its
  own yet, e.g a struct literal, is a node of its own.
* The function of the call doesn't need to be checked, only the function the call is in: each function gives its own
  calls when it is done, so nothing waits for the whole program. A function that is checked while the checks of
  another one run, e.g a function a check calls, is given to it after them.
* `compiler.reportAt(call)` is where a report with `null` is, and an error of a check that fails.

`fmt.checkFormat` is the check of `@fmt.FormatLike` functions, e.g `print`, `sprint`, `StringBuilder.add`, `errors.make`
and `cliError`: when the format is a literal or a constant of one, its number of places (each `%`) must be the number of
values. It was a special case of the compiler; now it is about 40 lines of `std/fmt/check.sd`. `compiler.error` and the
other reports aren't checked by it, as the prelude doesn't import `fmt`.

What a check costs: exporting a function is about 4,000 instructions for each call of `print` in it (with the rest of
its body), and running `checkFormat` on a call about 7,500. 3000 calls of `print` take about 3.5 ms more to check than
with no check, where the compiled check of the compiler took next to nothing. Exporting the tree is now half of it, so
writing the tree straight into the memory of the session, or compiling the checks with the x64 backend, is the next
step if checks get slow.

## Use cases, step by step

Compile-time code is foreign to most low level languages: C has the preprocessor, which only pastes text, and a
generated file is usually made by a separate script. In Saad the code that runs while compiling is ordinary Saad, the
same functions the program calls, and what it makes is checked like code you wrote.

### What `eval` does today

`examples/31_eval.sd` runs all of these:

```odin
CRC_TABLE       :: eval makeCrcTable();         // 256 numbers computed by a loop, stored in the data
ROUND_CONSTANTS :: eval roundConstants();       // SHA-256's 64 constants, from their formula (cube roots of primes)
TITLE           :: eval firstLine("README.md"); // a file of the build, inside the program

eval {                                          // checks that stop the build
    assert(ROUND_CONSTANTS[0] == 0x428a2f98);
}
```

More that works now:

* **Generating code files as part of the build.** The Postgres generator of `dbms` (`std/dbms/postgres/generate.sd`)
  is a program of its own that you run by hand. With `eval` it runs in the build, so the files can't get out of date:

  ```odin
  eval postgres.EntityGenerator{connectionString: "host=localhost dbname=shop", folder: "db"}.run();
  ```

* **Work done once instead of at every start**, e.g parsing the templates of `web/html` (`newTemplates("views")` reads
  and parses them when the program runs). An `eval` can parse them while compiling, and the program gets the trees,
  so it doesn't need the `views` folder when it is deployed.
* **Values that must be right.** A table of opcodes, a list of routes or a schema can be built and checked in an
  `eval { ... }`: a mistake is a compile error, not a bug found when the program runs.

### `insertcode`: code made by code

`insertcode text` puts code where it is written. The text is usually made by an `eval`, so it is a function of the
program that writes code. A struct's own `toJson`, written from its members:

```odin
User :: struct {
    name:  string;
    age:   int;
    admin: bool;
}

// Runs while compiling: writes the body of toJson for the type T, member by member
jsonWriter :: (T: *Type) -> string {
    sb := newStringBuilder();
    sb.append("sb := newStringBuilder();\n");
    sb.append("sb.append(\"{\");\n");
    for m, i in T.asStruct().members {
        if i > 0 { sb.append("sb.append(\",\");\n"); }
        sb.append("sb.append(\"\\\"%\\\":\");\n", m.name);
        sb.append("sb.append(json.encode(self.%));\n", m.name);
    }
    sb.append("sb.append(\"}\");\n");
    sb.append("return sb.toString();\n");
    return sb.toString();
}

extend User {
    toJson :: () -> string { insertcode eval jsonWriter(User); }
}
```

Three steps happen while compiling:

1. `eval jsonWriter(User)` runs. `User` there is the type as a value (see below), so the function can loop over its
   members.
2. The text it gives is parsed as the body of `toJson`, and checked like code you wrote: a typo in the generator is a
   compile error that points into the generated code.
3. The build writes it to `build/generated.sd`, where you can read it, step into it with a debugger, and see where it
   came from:

```odin
// Generated by insertcode at src/user.sd:14 in User.toJson
// from eval jsonWriter(User) at src/user.sd:14
sb := newStringBuilder();
sb.append("{");
sb.append("\"name\":");
sb.append(json.encode(self.name));
sb.append(",");
sb.append("\"age\":");
sb.append(json.encode(self.age));
...
```

The result is a `toJson` as fast as one written by hand: no reflection when the program runs, unlike `json.encode` of
an `any` today. The same pattern gives a `hash`, `==`, `clone`, a SQL `INSERT` or a binary encoder for any struct, and
it is what lets those move out of the compiler.

### Types as values

Today a type is only something you write in a declaration, and `typeInfo<T>()` gives its descriptor (`*Type`) when
the program runs. With types as values, a type name where a value is wanted *is* that descriptor, also while
compiling, so ordinary code can ask a type questions:

```odin
t := User;                                  // the same as typeInfo<User>()
print("% has % members\n", t.name, t.asStruct().members.count);

for m in User.asStruct().members {          // name, type, offset and attributes of each member
    print("%: %\n", m.name, m.type.name);
}
```

What it is for:

* **Generators**, like `jsonWriter(User)` above: the input of most generated code is a type.
* **Checks of a type while compiling:**

  ```odin
  eval { assert(Packet.size == 16); }                        // Packet is sent as 16 bytes
  eval { assert(User.asStruct().members.count <= 32); }     // a limit of the format it is stored in
  ```

* **Choosing a type:** `eval` turns a type value back into a type, e.g a buffer whose type depends on a constant:

  ```odin
  Buffer :: eval if BIG then typeInfo<[4096]u8>() else typeInfo<[256]u8>();
  ```

* **Tables of a type,** e.g the names of an enum: `extend enum E { names :: eval enumNames<E>(); }` instead
  of the compiler making `Color.names` itself (done, in `std/prelude/any.sd`).

### What can be simplified

**With `eval` alone, now:**

| Today | With `eval` |
| --- | --- |
| The 64 hand-written constants `K` of `std/crypto/sha256.sd` | `K :: eval roundConstants();` from their formula (checked: it gives the same 64 numbers) |
| The Postgres generator, a program you run by hand | `eval generator.run();` in the build |
| `web/html` parsing templates when the program starts | Parsed while compiling; the program doesn't need the files |

**With types as values and `insertcode`** (the table below): the default `hash`, the
text of `assert`, the format check of `print`, the lazy right side of `??`, `attributedFunctionList`, and the
reflection that `json` and `dbms` do when the program runs, which can become code generated for each type.

## What moves out of the compiler

| Special case today | Where | Becomes |
| --- | --- | --- |
| The default `hash` of a struct and of an enum | `default_struct_hash` in `src/typer.c` | A method with a body of `Hashable`, made with `insertcode eval ...` |
| ~~`E.count`, `E.names`, `E.values`, `E.from(n)` of an enum~~ | ~~`src/typer.c` and `src/ir_lower.c`~~ | Done: `extend enum E` in `std/prelude/any.sd` |
| The text of an `assert`'s condition | `src/typer.c` (`assert` by name) | A `Code` parameter, read as an `*ast.Code` |
| ~~Checking `print("% %", a)` against its arguments~~ | ~~`src/typer.c` (a parameter named `format`)~~ | Done: `@fmt.FormatLike` |
| `a ?? b` computing `b` only when `a` is empty | `check_optional_default`, `lower_optional_default` | `operator ??` with a `Code` parameter |
| The list of functions with an attribute | `attributedFunctionList` in `src/ir_lower.c` | An `eval` that collects them into a constant |
| Expression trees of short lambdas | **Done:** `Expr<F>` is gone; dbms reads the tree of a `Code<F>` | `Code` values |
| Generics and their instances | `<T>` throughout | One kind of instance: compile-time parameters |

## Not covered here

Some special cases are better done without compile-time code, as interfaces of the library:

* `c[k]`, `c[k] = v`, `[a, b, c]` and `for key, value in m` find methods by name (`index`, `indexRef`, `add`,
  `reserve`, `set`). Interfaces `Indexable<K, V>`, `Buildable<T>` and `KeyValueIterable<K, V>`, like `Iterable<T>` for
  `for x in c`, would replace the names.
* The conversions of a `T` and of `null` to a `?T`.

## Later

* **A build program:** an `eval` that gets the declarations of the program as they are checked, and can add code, like
  Jai's message loop. It needs everything above first.
* **A JIT** of `eval` through the x64 backend, if the interpreter is too slow for real programs.

## An order to build it in

1. **Done:** the IR interpreter and `eval ...` of numbers, `bool` and strings. Still to do for it: a test where every
   test program's `main` also runs in the interpreter, with the same output as the compiled program.
2. **Done:** results of any type, copied into the data with what they point to. Any C function and library, `print`
   and file reading in an `eval`. `eval ...` and `eval { ... }` at the top of a file.
3. **Partly done:** a type name where a value is wanted is its `*Type` (`t := User;`, `f(int)`, `[int, string]`).
   `T :: User;` is the type itself. `T.type` is the descriptor of any named type (`*TypeStruct`, `*TypeEnum` or
   `*Type`), and `extend int { @static ... }` gives static functions to `int`, `string` and enums. All of it works in an
   `eval`, e.g `N :: eval User.type.members.count;`. A type name stays the type on the left of `.` (`Color.red`), as a
   callee, and where an `ErrorKind` is wanted (`err.is(QueryError)`). `eval expr` where a type is written uses a
   `*Type` known while compiling as the type, and `typeof(x)` is the type of `x`, as a type and as its `*Type`. Still to do: types that aren't
   names as values, e.g `[256]u8` or `List<int>` (for now `typeInfo<[256]u8>()`).
4. **Partly done:** `insertcode text` of a string known while compiling, as statements in a function and as an
   expression. The code is checked where it is written, and written to `build/generated.sd` under the file, line and
   function of its `insertcode` and the `eval` that made it. Errors in it point into `generated.sd`, with a note at the
   `insertcode`. Still to do: `insertcode` of declarations (at the top of a file and in a struct), and a debugger stepping through
   `generated.sd` (for now it shows the line of the `insertcode`). Then move the default `hash` out. Done:
   `extend enum E`, and with it `count`/`names`/`values`/`from` of enums are library code.
5. **Compile-time parameters,** with `<T>` as the short way to write a `#T: Type`.
6. **Partly done: `Code` values.** `assert` is library code (`std/prelude/assert.sd`), and dbms reads the trees of
   `Code<F>` lambdas instead of expression trees, which are gone. `@compiler.CheckCalls` runs a check at each call of a
   function, and the format check of `print` is one. Still to do: `??`.

Each step is a pull request with its tests, and each step that moves something out deletes the compiler's code for it.

## Open

* The syntax: `eval`, `insertcode` and `typeof` are keywords; `Code` is a type of the compiler, and `#name:` may follow `#if`. `insert` as a keyword was left out, as it is a name of methods and enum values, e.g `KeyboardKey.insert`. Jai writes compile-time parameters with
  `$`, which Saad doesn't use yet.
* Whether an `eval` may write files only into the build directory.
* What the language server does with a slow `eval`: wait (with the time limit), or use the last result it had.
* Caching the results of `eval` between builds, by the code of the functions it called and its arguments.
