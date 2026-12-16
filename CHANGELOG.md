# Changelog

What changed in each version of Saad: the language, the compiler, the standard library and the tools. The newest is first.

## Unreleased

* `saad build --project <folder>` imports the namespaces of that folder instead of the folder of the main file, e.g for a
  tool in `scripts/` that uses the program beside it.
* `web`: the value of a `{segment}` of a path is `%XX` decoded, e.g `/files/12%3Aab` gives `12:ab`, as `http`'s
  routes already did.
* `web` is routers: `web.newRouter(template)` is the root of an app, `router(path)` a router inside one, and
  `handle(method, function, path := "")` a handler at its path and name, or the path given. Each router has an
  `onEnter`, an `onLeave` and an `onError`: the onEnters run from the root in, the onLeaves back out, and an error goes
  out to the nearest onError. Signing in, roles and the format of errors are the program's own hooks. `onResult` and
  `session.base.arguments` let a router take a format of its own, e.g an RPC envelope. `Method` has `.put`, `.patch`
  and `.delete`. `web.badRequest(format, args...)`, `web.unauthorized`, `web.forbidden`, `web.notFound` and
  `web.conflict` make the errors of those statuses. **Breaking**: `@web.endpoint`, `newApp`, `onStart`, `onFinish`,
  `onAuthorize`, `startSessionsFrom`, `setMessage` and `errorKinds` are gone. A handler is marked `@web.handler` and
  added with `handle`; `onStart`/`onFinish` are the root's `onEnter`/`onLeave`, `startSessionsFrom` the template of
  `newRouter`, and `setMessage` the root's `onError`. `web.NoEndpoint` is `web.NoRoute`
* `dbms.postgres.EntityGenerator` keeps an enum label that is a keyword as it is, e.g `.new`, instead of `._new`, which
  wasn't the label when written back.
* `net`: TLS on Windows trusts the root certificates of Windows. A DLL of OpenSSL, e.g of PostgreSQL, has none of its own,
  so every https request failed with `unable to get local issuer certificate`
* A function of C as a value: `extern (...) -> T`, e.g of `GetProcAddress` or `dlsym`. A call through it is a call of C.
  Before, a function type of Saad was the only one, which passes hidden pointers for the results and takes an odd
  address for a closure, so calling a function of a DLL through it crashed
* `net`: TLS on Windows calls the functions of the DLLs of OpenSSL as functions of C. It crashed with an access
  violation at the first https request, e.g `http.post`
* `time.local()`: the time now in the zone of the computer, with daylight saving time, e.g for the date of today where
  the program runs, and `time.localOffset()`, its offset in seconds east of UTC
* `web`: `app.onError(hook)` is called with every error a request ends with, and the status it gives: thrown,
  returned, a Panic, a wrong parameter, or a path without an endpoint (then without a session). With it, web leaves
  printing the 500s to the program, e.g to log them
* `errors.describe(err)`: the whole error as text, with its kind, its trace and its causes, as an error that nothing
  catches is reported
* `saad run`: a program that ends with an exit code that isn't 0 is said to, instead of "There were errors.", and a crash
  is named, e.g `The program crashed: access violation, ... (exit code 0xC0000005)`
* `web`: an endpoint whose result is a `web.File{name, contentType, data, inline}` answers with the bytes instead of
  JSON, e.g an attachment to download. The name goes in `Content-Disposition` in ASCII and in UTF-8, so any name is
  saved as it is
* `postgres.EntityGenerator`: `fileNames: .camelCase` names the files of the rows and enums in camelCase, e.g
  `entity/orderItem.sd`. The default stays `.snakeCase`
* `web`: `app.startSessionsFrom(template)` gives each new session a copy of the template, e.g a pointer to what lives
  as long as the program, so endpoints reach it through their session instead of a global. A session without a
  template now starts as zeros, not with what was in the memory of the request before
* `json` and `toml` are in the folder `std/encodings/`, as the namespaces `encodings.json` and `encodings.toml`, so
  a program writes `import encodings.json;` and `import encodings.toml;`. They are still used as `json.encode(x)` and
  `toml.decode<T>(text)`. More formats of data go there too
* `std/encodings/toml`: `toml.parse(text)` gives a `json.Value` of a TOML text, and `toml.decode<T>(text)` reads it into a struct
  with the rules of `json.decode`, e.g a file of settings. Tables, arrays of tables, dotted and quoted keys, inline
  tables, all the strings, numbers and booleans of TOML; dates are strings
* `s.trim()`, `s.trimStart()` and `s.trimEnd()`: a string without spaces, tabs and line breaks at its ends, without a copy
* `postgres.runScript(&conn, sql)` runs SQL of several statements, e.g a migration from a file (`PQexec`)
* `crypto.seal(key, message)` and `crypto.open(key, sealed)`: encryption with a key, e.g of a token a program keeps in
  its database. ChaCha20 (RFC 8439) with a random nonce, signed with HMAC-SHA256; `open` gives false when the sealed
  bytes were changed or are of another key. `crypto.chacha20` is the cipher itself. See `std/crypto/seal.sd`
* `dbms`: the files of `postgres.EntityGenerator` compile again: relation methods are written without `method`, and
  `dbms.related` (the one end, e.g `post.author()`) works again since lambdas became `Code`. `where`, `orderBy` and
  `select` compute the values of a lambda that aren't of the row when they are called, so a query given by a function
  or a method, e.g `author.posts()`, no longer reads the stack of a function that returned. Tested on SQLite in
  `tests/std/dbms_relations.sd`
* Kind enums: `NodeKind :: enum: Node { ... }` is the kind of the struct `Node`, whose one `NodeKind` member is its kind.
  `value: Type` on an enum value gives it a subtype, the struct that a struct holding that kind is, and
  `expr: Expr { name: Name, binary: Binary }` names a group of values with the subtype they have in common. Each subtype
  embeds the one of its group, or `Node`, first, which is checked with the enum. The enum is still a plain integer,
  numbered in the order the values are written. Checking the kind of a pointer, e.g
  `if n.kind == .binary { n.op }` or `switch n.kind { case .expr { n.type } }`, gives it the type of a pointer to the
  subtype in that block, until it is given another value. See docs/kind_enums.md
* Two values of an enum with the same name are an error
* The op of an `ast.BinaryExpr` is an `ast.BinaryOperator`, e.g `.add` or `.member`, and of an `ast.UnaryExpr` an
  `ast.UnaryOperator`, e.g `.not` or `.spread`, instead of a string. `op.text()` is how it is written, e.g `"+"`.
  `ast.AstKind.struct_literal` is `.structLiteral`
* `TypeKind` (`enum: Type`) and `ast.AstKind` (`enum: Code`) name the struct of each kind, so a check of the kind gives a
  `*Type` or an `*ast.Code` its struct, e.g `if t.kind == .struct { t.members }` and `case .binary { c.op }`. The
  library and the tests lost 65 casts (40 in `std`, 25 in tests) and 3 `asStruct()`/`asEnum()` calls with it
* A check of the kind narrows the rest of the block after an early exit, e.g `if n.kind != .binary { return; }`, and a
  `Code` parameter, also in an `if` that is known while compiling
* A union and an optional are kinds of `TypeKind`, `.union` and `.optional`, in the group `.struct` with `.plainStruct`,
  so checking them narrows, e.g `if type.kind != .union { return; } type.variant(name)`. `TypeFlags` no longer has
  `isUnion` and `isOptional`, and the compiler finds the kinds and flags of `runtime.sd` by name. `assert(t.kind == .struct)`
  compares to the group

* Closures: a lambda can use the locals and parameters of the functions around it, e.g
  `ages.filter(a => a >= minAge)`. Each one is copied when the lambda is made, and assigning to it in the lambda is an
  error (capture a pointer to change a variable). The copies are in the frame of the function that made the lambda,
  so returning such a lambda, giving it to a global or storing it through a pointer is an error. `escape(f)` copies
  them to an allocator, so the lambda can outlive its function. A function value is still one word, and a lambda with
  captures can't be given to a C function. See docs/closures.md
* A generic function whose result is a type parameter takes it from the type wanted of the call, e.g `F` in
  `return escape(x => x + n);`
* `Code` parameters: a parameter of type `Code<T>` or `Code` takes the code of its argument instead of its value. The
  function is put in where it is called, and `insertcode c` puts the code there, where it runs with the names of where
  it was written, as often as the function wants. `c.text` is its text and `c.type` its type. The code is an
  expression, e.g `measure("load", loadAssets())` or `orElse(age, defaultAge())`. See docs/compile_time.md
* A `Code` parameter read as a value is an `*ast.Code`, the tree of its code, from the namespace `ast` of the prelude
  (`std/prelude/ast.sd`): a struct for each kind of node (`Identifier`, `Literal`, `BinaryExpr`, `UnaryExpr`,
  `FunctionCall`, and `Expr` for the rest), each embedding a `Code` of `kind`, `type` and `text`, so a node is a
  `*ast.Code` where one is wanted. A member `a.b` and an index `a[i]` are
  a `BinaryExpr` with the op `.` and `[`, e.g `if c.kind == .binary { b := c as *ast.BinaryExpr; ... }`
* A lambda given for a `Code<(T) -> U>`, e.g `where(u => u.age >= minAge)`, is an `ast.Function` with `isLambda`, like an expression tree:
  its parameters are `Identifier`s with their index in `parameter`, a part that doesn't use them is an `ast.Value`
  whose `value()` computes it when called (with the captures of the lambda), and a struct literal is an
  `ast.StructLiteral`. The lambda is a closure, so `insertcode c` runs it. The lambda's result binds `U`

* The tree of a `Code` is known while compiling: `c.kind`, `b.op`, `text`, `name`, `type` and `call.args.count` of it
  and of its parts (e.g `b.left`, `call.args[0]`, and a local `b := c as *ast.BinaryExpr`) are constants. An `if` that
  compares them with literals checks and compiles only the branch that runs, and one that returns leaves out the rest of
  its block. `insertcode b.left` puts a part in
* `assert` is library code: a function with a `Code<bool>` parameter in `std/prelude/assert.sd`, and the compiler's
  special case for it is gone. It can't be a value anymore (`f := assert;`), and a failing comparison of two constants
  also says their values
* A function with `Code` parameters takes arguments by name and default values
* Expression trees are gone: `Expr<F>`, `ExprNode` and `std/prelude/expression_trees.sd`. dbms takes its lambdas as
  `Code<F>` and makes SQL of their `ast` trees when the query runs, as before. A lambda given for a `Code<F>` is checked
  like an expression tree was: a call in it that gives a value and an error is its value, e.g `p.author()` of
  `p => p.author().name`, and then the lambda can only be read as a tree, not run with `insertcode`. Unlike an `Expr`, a
  `Code` can't be the type of a variable or returned
* A method of a generic struct with a `Code` parameter, e.g `where :: (c: Code<(T) -> bool>)` of `Query<T>`, takes `T`
  from its receiver
* `compiler.error`, `compiler.warning`, `compiler.info` and `compiler.hint` (`std/prelude/compiler.sd`) report like the
  compiler: at a known part of a `Code`, e.g `compiler.error(b, "% is divided by zero", a.text)`, while compiling a
  function with `Code` parameters, or at the `eval` that runs them. An error fails the build
* A local given what is known of a `Code` is known too, e.g `op := b.op;` and `isComparison := op == "==" || ...;`,
  and an `if` of it is folded. `for arg in call.args { ... }` of a known call puts its body in for each argument
* The format of `print` and the others is checked against the number of values also when it is a constant, e.g
  `LINE :: "% of %";`
* `@compiler.CheckCalls(check)`: an attribute of a function whose check runs while compiling, at each call of it, with the
  tree of the call (`*ast.FunctionCall`: its arguments, the parameter of each, the variadic parameter, and the value of
  a constant argument). The check reports with `compiler.error` and the others, at an argument or at the call. It runs
  in the interpreter of `eval` and keeps its globals from one call to the next. The format check of `print`, `sprint`,
  `StringBuilder.add`, `errors.make` and `cliError` is such a check, `fmt.checkFormat` in `std/fmt/check.sd`, and the
  compiler's own is gone
* `@fmt.FormatLike`: a function of the program with a format and values, like `print`, has its format checked too.
  `@compiler.CheckCalls` can be given to an attribute struct, e.g `FormatLike`, and its check runs for the functions
  that have that attribute
* `CheckCalls` is library code too: once a function is checked, the compiler exports its typed tree into the memory of the
  interpreter and gives it to `compiler.functionChecked`, when it calls functions with attributes. The tree has the
  body (`ast.Block` and `ast.Statement`, with `ast.AstKind` values `block` and `statement`), and `function.calls`, the
  calls of functions with attributes, each with the attribute values of the function it calls (`call.attributes`).
  `functionChecked` runs the checks of `CheckCalls`. The attributes of `compiler.sd` are for compiling: a generic function
  can have them, and they aren't in `attributedFunctions()`
* The interpreter of `eval` translates each function once into operations of its own: typed, with their registers and
  constants worked out, locals in registers, and a jump of their own to the next operation. A check of a call of
  `print` takes about 15,000 instructions, of which 10,000 are the interpreter (it took 76,000 before)
* The interpreter puts small functions in where they are called, keeps a string local in two registers, and does an
  add with its overflow check and a compare of strings as one operation each. A check of a call of `print` takes about
  11,800 instructions now
* `eval` calls C functions that take or return structs by value, e.g `DrawTexture(texture, x, y, tint)` of raylib,
  and with more arguments than registers, on Linux and macOS. `extern "raylib.dll"` loads `libraylib.so` there
* An `eval` runs as long as it takes, e.g a whole game with raylib in `main :: () { eval { ... } }`. Only the language
  server (`saad index` and `saad complete`) stops one after about 4 billion steps, so the editor doesn't hang
* The sides of a comparison don't take the type wanted of it, so `ok: bool = p == {1, 2}` works, and a struct literal
  without its type on one side takes the type of the other

## Update v0.27.0 - 8. Dec 2026

* `extend enum E { ... }` gives constants and static functions to every enum, with `E` the enum. `count`, `names` and
  `values` are constants there now (e.g `count :: E.type.values.count;`), made while compiling once for each enum, so
  `[Color.count]int` still works; `from(n)` is a static function, called as `Color.from(n)`. All of it is in
  `std/prelude/any.sd`, not the compiler. An enum may have values named `count` or `names` now: its own value comes first.
  A `@static` function without parameters is called with `()`, and calling a constant is an error
* A read of a type's descriptor is a constant where one is wanted, e.g `N :: Color.type.values.count;` or
  `[User.type.members.count]int`. It runs while compiling, like an `eval`
* The compiler's timing report has an `Eval` line: the time spent in `eval`, which the Typing line no longer counts
* `insertcode text` puts code where it is written, from a string known while compiling, e.g
  `describe :: () -> string { insertcode eval describer(Player.type); }` or `x := insertcode "a + b";`. It is checked like
  code written there. Every piece is written to `build/generated.sd` under a comment with the file, line and function
  of its `insertcode` and the `eval` that made it, and an error in it points there, with a note at the `insertcode`.
  Statements in a function, expressions, and declarations at the top of a file (functions, constants, structs and
  `extend` blocks, which belong to that file and its namespace). Lesson 32 shows it
* `build/generated.sd` is grouped by file, with a banner above each file's pieces, sorted by line, and each piece ends
  with `// End of insertcode at file:line`. Each piece is compiled where its `insertcode` is, in that scope, so two
  pieces may declare the same local names. The debug information has its lines, so a debugger steps through it
* In an editor, the language server doesn't run `insertcode`: it reads the pieces of the last build from
  `build/generated.sd`. Their names are known, hover on `insertcode` shows its code, and go to definition jumps to it
* If-then expressions: `if c then a else b` is an if that gives a value, e.g `biggest := if small > large then small else large;`.
  It always has an `else`, only the value it picks runs, and `else if ... then` goes on. `then` is a keyword now
* `typeof(x)` is the type of `x`, not its name: as a type (`copy: typeof(x) = x;`, `Copy :: typeof(x);`) and as a value,
  its `*Type` (`typeof(x) == int`, `typeof(x).name` for the name). `typeof(User)` is `User`. Code that used the string
  writes `.name`
* `eval expr` where a type is written runs `expr` while compiling and uses the `*Type` it gives as the type, e.g
  `buffer: eval pick(BIG);` with `pick :: (big: bool) -> *Type`, or `Index :: eval if BIG then i64 else i32;`.
  It was written `#type(expr)`, which is an error now that says so
* `#insert(...)` is the keyword `insertcode` now, e.g `insertcode eval jsonWriter(User);`
* The compiler builds on Windows again: the interpreter of `eval` doesn't include `<windows.h>`, whose `TokenType`
  clashed with the compiler's. `runtests.sh` builds it for Windows with MinGW when it is installed
* Types as values: a type name where a value is wanted is its descriptor, a `*Type`, the same as `typeInfo<T>()`, e.g
  `t := User;`, `describe(int)` or `[int, string, User]`. A constant `T :: User;` is the type itself: `T.make()`,
  `x: T`, `T{...}`. A `*Type` variable is only the descriptor, and `t.make()` on one is an error with a hint
* `T.type` is the descriptor of a named type: a `*TypeStruct` of a struct (`User.type.members`), a `*TypeEnum` of an
  enum, else a `*Type` (`int.type.size`). It works in an `eval` too
* `@static` functions in an `extend` block of any type, also `int`, `string` and enums, e.g `int.parse("42")`
* `eval expr` runs code while compiling, e.g `FIB :: eval fib(20);`, and `eval { ... }` runs a block. `eval` is a keyword now: the method `eval` of
  `web/html.sd` is `evaluate`. Its value, a number, a `bool` or a string, becomes
  a literal of the program. It can call any function of the program and the standard library, also generic ones, and
  the C functions of memory, files, the clock and maths. A failed assert, a panic or a thrown error is a compile error at
  the `eval` with its message. It runs in a new interpreter of the IR, `src/ir_interp.c`
* `eval ...` gives any value: structs, arrays, lists, maps, pointers, optionals, unions, functions and interface values
  are copied out of the interpreter with what they point to, into the data of the program. A list from an `eval` can
  still grow and be freed. A `eval` can call any C function, also of a library it loads, and `eval ...` /
  `eval { ... }` at the top of a file runs for what it does
* The methods on slices are written in `Iterable` and `Sequence` (`collections/interfaces.sd`), no longer in the
  compiler's list: slices get them with `@implements(Sequence<T>) extend []T` in `std/prelude/slices.sd`. `extend []T
  { ... }` adds methods to slices in any library. `toSet`, `toMap` and `groupBy` are methods of `Iterable` now
* The methods of slices are methods of one method holder, like those of `string` and `any`: `xs.sort()` is found by
  ordinary method lookup. The compiler's own registry of slice methods and its call rewriting are gone
* The methods of enum flags (`has`, `hasAny`, `with`, `without`, `isEmpty`) are declared in user space with
  `extend enumflags F { ... }` in `std/prelude/runtime.sd`. The compiler's rewrite to `flagsHas(...)` is gone
* Fixed: building the compiler with MinGW failed on `strndup`
* Operators can be generic, e.g `operator + :: <T>(a: Vec<T>, b: Vec<T>) -> Vec<T>`. An operator of the exact types wins.
  `null` can be written as a parameter type
* `==` and `!=` of optionals are generic operators of `collections/optional.sd`; the compiler's comparison of optionals is
  gone. `x == y` of two `?T` now uses the `==` of `T`, e.g an `operator ==` of the program
* An `extend` block can have `@static` functions, e.g `extend Point { @static origin :: () -> Point { ... } }`
* `@static` functions in an `extend` block of a generic type, e.g `extend List<T> { @static repeated :: ... }`, called as
  `List.repeated<int>(3, 7)`, `List.repeated(3, 7)` or `List<int>.repeated(3, 7)`. They are seen where the library is imported, like
  extend methods
* `for x in c`, passing `c` as a `[]T` and printing it through `elements()` need `@implements(Iterable<T>)` now, not just
  a method named `elements`. The call stays static: it is the type's own `elements()`
* A library method with the name of a prelude method on the same type, e.g `has` in `extend enumflags F`, is reported
  once at the library's method, not at the prelude

* `method` inside a type is an error now, with a hint: inside a type a function is a method
* The language server: completion lists the methods that interfaces give a type, hover names the interface, and in
  VS Code the quick fix "Implement the missing methods" writes the methods an `@implements(...)` requires

* `@implements(...)` before an interface: it requires what those require, gives their methods too (its own win), and
  its values are values of them, e.g a `Sequence<int>` where an `Iterable<int>` is wanted
  (`tests/interface_inheritance.sd`)

* A struct with `elements()` still loops and prints, but has the methods on slices only through `@implements`:
  `@implements(Iterable<T>)` gives those that read (`contains`, `map`, `filter`, ...), `@implements(Sequence<T>)` also
  those that reorder (`sort`, `reverse`, `swap`, ...). `List` is a `Sequence`; `Set`, `Map` and `PriorityQueue` are
  `Iterable`s. A missing one says which interface has it, e.g `set.sort()`

* A method of an interface can have a body, and `@implements(A, B)` before a struct or an `extend` block gives the type
  those methods, with its own winning. What the interfaces require is checked at the declaration
  (`tests/implements.sd`)

* `extend Type { ... }` adds methods to a type declared elsewhere, with the syntax of methods inside a struct, e.g
  `extend raylib.Vector2 { length :: () -> f32 { ... } }`. A generic type names its type parameters by position and can
  require something of them, `extend Box<T: Show> { ... }`. `extend` is a keyword now (`tests/extend.sd`)

* Inside a struct, a function is a method without `method`: `length :: () -> f64 { ... }`, and `scale :: * (f: f64)` is
  one that changes `self`. `@static` makes a function of the type, e.g `@static make :: (...) -> List<T>`, called as
  `List.make(...)`. `method` inside a struct still works. The standard library, the tests and the examples are written
  the new way (`docs/extend_and_implements.md`, `tests/implicit_self.sd`)

* `Set<T>` in the prelude: `add`, `tryAdd`, `has`, `remove`, in the order the values were added, a literal
  `s: Set<int> = [1, 2]`, and `for x in s`. Lists, arrays and slices have `toSet()`, `toMap(x => key)` (the last element
  of a key wins) and `groupBy(x => key)` (a `Map<K, [..]T>`) (`docs/collections.md`, `tests/sets_and_maps_of_lists.sd`)
* A struct without a `hash` method has one made of the hashes of its members, the way `==` compares it member by member,
  so it can be the key of a `Map` or a value of a `Set` without writing one. An enum's is the hash of its number. A
  struct with an `operator ==` of its own, or a member that can't be compared, still needs one, and the error says why
* The language server goes to the definition of `assert` and shows it on hover. A statement `assert(...)` is rewritten by
  the compiler, which left its name out of the index, so it looked like a keyword. `assert` is also no longer in the
  language server's keywords
* The functions of the prelude that only the compiler calls are `@private`, so programs and completion don't see them:
  `assertFailed`, `traceThrow`, `traceReturn`, the `panic...` of the failed checks (e.g `panicIndexOutOfBounds`), and
  `startThreadBlocks` and `newThreadBlock`. `panicAssertion`, which nothing called anymore, is gone
* A big struct is also passed by reference when the caller takes the address of the local elsewhere, e.g
  `b.bump(); b.sum();` with `bump :: method (b: *Big)`, or `p := &b`. What matters now is that the address is never
  kept (stored outside the function's locals, returned, or given to a function that keeps it); the compiler then checks
  that nothing changes the local between the argument copy and the call, or through another argument of the call
  (`src/ir_args.c`, `tests/big_arguments.sd`)
* A struct (or array) bigger than 16 bytes that a function only reads is passed by reference: the function reads it
  where the caller has it, without a copy. One that the function changes is copied once, on entry, instead of twice (by
  the caller and by the function). The compiler proves it on the IR of the whole program (`src/ir_args.c`): the function
  never writes through the parameter or keeps its address, and the caller's value is a local whose address isn't given
  away, so nothing changes it during the call. Calls through function pointers and interfaces, and C functions, still
  get a copy (docs/backend.md, `tests/big_arguments.sd`)
* A method written inside a generic struct of a namespace is seen wherever the type is, like one of a struct that isn't
  generic. It was taken for an extension method of the namespace, so e.g `db.posts.where(...)` of `dbms.Table<T>` needed
  `import dbms;`, and `examples/blog` didn't build (`tests/generic_methods_seen.sd`)
* `assert` is a function of the prelude, in `std/prelude/assert.sd`, instead of a keyword, and takes a message:
  `assert(user.age >= 18, "only adults")`. A failed assert says what it compared: the text of the condition, and for a
  comparison the values of its two sides, which are worked out once:

  ```
  Panic: Assertion failed: xs.count == 3
      left:  2
      right: 3
  ```

  The compiler gives a statement `assert(...)` of the prelude the text and the values (`check_assert_call()`), and the
  failure is reported by `assertFailed` of assert.sd, which is left out of traces, so the place of the assert is still
  first (docs/errors.md, `tests/assert.sd`)
* A return can give the values of a call that gives several together with other values, e.g
  `return grid.fromIndex(index), true;` in a function that returns `(int, int, bool)`, or `return pair(), pair();`
  (`tests/return_values_of_calls.sd`)
* `List.filled(count, value)` makes a list of `count` copies of a value, and `xs.fill(value)` makes every value of a list
  the value. Lists in the value get memory of their own for each element, so a grid is one line:
  `grid := List.filled(n, List.filled(n, false));` (docs/collections.md)
* A hover in the editor shows the attributes of a declaration above its signature, as they are written, e.g
  `@Route("/posts")` of a function, `@attribute` of a struct or `@json.Field(name: "id")` of a member. `saad index`
  gives them with each symbol (docs/lsp.md)
* The methods on slices work on a collection through a pointer too, e.g `self.sort()` in a method of the collection, or
  `p.sort()` of a `*List<int>`: it was "'sort' is not a member", and `self.elements().sort()` was needed
* Completion on `self.` in a method of a generic struct, e.g of `List<T>`, gives its members and methods (it gave
  nothing), and the methods on slices that it offers on a collection say that they work on its `elements()`
* The collections of the prelude are the namespace `collections`, a file for each: `std/prelude/collections/list.sd`,
  `map.sd`, `optional.sd`, `hash.sd` and `interfaces.sd`, instead of one `collections.sd`. Every file has them as if it
  had `use collections;`: its own declarations and its uses win over them, and `collections.List<int>` names one with
  its namespace. `allocateNew` and `allocateCopy` (of `new`) are in `allocator.sd`, and the helpers of enums in `any.sd`
* A namespace that a file uses wins over the prelude, whichever comes first, e.g an `Entry` of its own
* `toList()` and `toSlice()` on fixed arrays, slices and lists: a copy that can grow, and a view
* A slice of a constant array is of a copy: `Nums.sort()` of a constant `Nums :: [5, 4, 6];` crashed, as the
  constant is in read-only memory. It sorts a copy now, and the constant doesn't change
* docs/arrays_slices_lists.md: what tells a fixed array, a slice and a list apart, and how to go from one to another
* A function of a generic struct that doesn't use the struct's type parameters can be called on the generic struct
  itself, e.g `List.makeStatic<int>()` with `makeStatic :: <U>(...) -> List<U>` inside `List :: struct <T>`. One that
  uses `T` still needs type arguments, e.g `List<int>.make()`, and the error says which parameter it uses
  (docs/generics.md, `tests/generic_struct_functions.sd`)
* Where a method can be called has a rule of its own, which doesn't depend on the order of the files (docs/namespaces.md):
  a method declared with its type is seen wherever the type is, and one that another namespace declares (an extension,
  e.g `xz :: method (v: raylib.Vector3)` in a namespace game) is seen in that namespace and where it is imported or used.
  Every method is put on its type before anything is checked: a method on a type of a `use` or an import could be
  missing in another file of the namespace, depending on the names of the files
* A file only sees its own namespace, its imports and the prelude. It also saw the declarations of the files that were
  parsed before it, e.g a function of a namespace it didn't import
* The x64 backend takes about half the time: the labels of the code of a function have no names (they aren't in the
  program), runs of instructions are one item of the assembler until a jump or a label, and the live intervals are
  ordered by counting their starts instead of with qsort. aov: x64 codegen 0.110 s -> 0.062 s, the same program
* The files are parsed on several threads, as many as the computer has processors (`saad build --threads N` for
  another number). They are parsed in waves: the main file, then all the files it uses at once, then the files those
  use, and so on. Each file is parsed with a parser of its own, and the main thread takes the files over in the order
  they were found, so the program and its errors are the same with any number of threads. aov parses in 26 ms instead
  of 48 ms on 4 cores
* The report of `saad build` gives the time on the wall on Linux too, so the parse on several threads shows
* Two enums of the same name in two namespaces are two enums, e.g a `Kind` in `game` and one in `ui`. It was "Compiler
  Error: Found an existing enum definition for Kind"
* The x64 backend makes the machine code directly: x64_emit.c gives the assembler each instruction as an opcode and its
  operands, instead of writing assembly text that the assembler then read again. The programs are the same, byte for
  byte, and a build takes less time, e.g 0.18 s instead of 0.32 s for `examples/blog/server.sd`. `build/out.asm` is only
  written with `saad build --dump` now, as a listing that `x64_assemble()` can read again (docs/backend.md)
* `os` names: the functions that give information start with `get`, and names aren't shortened.
  `os.makeDir` is `os.makeDirectory` and `os.listDir` is `os.listDirectory`
* `os.Path`, a newtype of `string` for paths, which the functions of `os` take and give. A string written in the program is
  one, e.g `os.readFile("config.txt")`, and another string is cast, e.g `args[1] as os.Path`. Its methods: `join`,
  `getBaseName`, `getDirectoryName`, `getExtension`, `withExtension`, `isAbsolute` and `toString`, and `os.joinPath`
* New in `os`: `getCurrentDirectory`, `setCurrentDirectory`, `getExecutablePath`, `getHomeDirectory`, `getTempDirectory`,
  `getProcessorCount`, `exists`, `copyFile`, `makeDirectoryAll`, `removeDirectory` and `getFileInfo`. A `FileInfo` is the
  same on Windows and Linux: the size, all of Windows' attributes (`os.FileAttributes`), the times it was made, read and
  written, the number of links, and the ids of the file and its volume
* A constant array of the values of an enum that is declared further down, or in a file of the namespace that is checked
  later, had no size, so its elements read other data, e.g `Kinds :: [Kind.car, Kind.bus];` above `Kind :: enum {...}`
* A constant whose value uses itself is an error instead of a crash of the compiler, e.g `A :: B; B :: A;`, or a constant
  `Named :: [Named{...}];` above a struct of the same name
* The files of a folder are read in the order of their names, so a program is compiled the same on Windows and Linux
* `saad build` exits with 1 when the program has errors, like `saad check` (it was -1, which Windows gives as 0xFFFFFFFF)
* `net`: a `listen` or `dial` that fails on Windows has the kind of its error again, e.g `net.InUse` or `net.Refused`
* The tests run on many threads, each as a process of its own: `.\runtests.ps1 --threads 16`, with a summary and the
  time at the end. `saad build --out <file>` writes the program there instead of `build/out.exe`
* Newtypes: a string literal next to a newtype of a string is one, e.g `path == "out.exe"`, and a method of a newtype can be
  called above where it is declared (docs/newtypes.md)

## Update v0.26.0 - 22. Nov 2026

* Reflection is easier to use, with fewer casts (docs/reflection.md):
  * The descriptors `TypePointer`, `TypeArray`, `TypeEnum` and `TypeStruct` embed their `Type` (`@embed base: Type`), so
    `structType.name` works and they are a `*Type` where one is wanted. `type.asStruct()`, `asEnum()`, `asArray()` and
    `asPointer()` give them, or null for another kind. `TypePrimitive`, `TypePrimitiveKind` and `TypeAny` are gone: bool,
    the numbers, string, void and any are a `Type`, and an integer is told apart by its size, `isSigned()` and `isChar()`.
    `TypeArray.kind` is `arrayKind`
  * Methods of `Type` for what libraries asked by hand: `isList()`, `isMap()`, `isSlice()`, `isSequence()`, `isInteger()`,
    `isSigned()`, `isChar()`, `elementType()`, `pointee()`, `optionalType()`, `keyType()`, `valueType()`,
    `integerRange()`, `member(name)`, `variant(name)` and `valueNamed(name)`. The compiler sets the new flags `isSigned`,
    `isChar`, `isList` and `isMap`. `typeInfo<T>()` is the descriptor of a type
  * Methods can be declared on `any`, and the prelude has methods that read and change a value through its type
    (`std/prelude/any.sd`): `anyOf(&x)`, `to<T>()`, `ref<T>()`, `set(value)`, `toInt()`, `setInt(n)`, `setIntText(text)`,
    `toFloat()`, `setFloat(f)`, `enumName()`, `setEnum(name)`, `addFlag(name)`, `count()`, `element(i)`, `add()`,
    `resize(n)`, `entry(i)`, `put(key)`, `member(name)`, `memberAt(m)`, `deref()`, `allocate()`, `optional()`,
    `setOptional()`, `clearOptional()`, `variant()`, `setVariant(name)` and `zero()` (`tests/reflection_values.sd`)
  * They replace `TypeEnum.readValue`, `TypeStruct.optionalValue`, `setOptional`, `variantOf`, `setVariant`,
    `isPrimitive` and `reflect.makeAny`. fmt, json, web, html, dbms, sqlite, cli and reflect use them, instead of their
    own copies of reading integers, writing enums, the elements of lists and the layout of a Map
  * `type.is<T>()` and `value.is<T>()` check a type by its descriptor instead of its name, so a struct of a program named
    like `time.Time` isn't taken for one. The standard library and `attributeOf` check types like that, instead of
    comparing `type.name` with a string or `typeof`
  * The nodes of an expression tree have the type of their part, `ExprNode.type`, e.g `int` of `x.age`. dbms makes SQL of
    the methods of texts and times only when they are called on a text or a `time.Time`, so a method `after` of another
    type is an error of the query instead of a `>` (docs/expression_trees.md)

## Update v0.25.1 - 22. Nov 2026

* The parser of the command line is the namespace `cli`, with shorter names: `cli.parseArguments<Options>()`,
  `@cli.Options`, `@cli.Arg`, `cli.Naming`, `cli.wasGiven(&options, &options.seed)`, `cli.parseArgumentsFrom<T>(...)`,
  `cli.helpOf<T>()`, and the error kinds `cli.UsageError` and `cli.HelpRequested`. They were `os.parseCliArguments`,
  `@os.CliOptions`, `@os.CliArg` and so on (`std/cli/cli.sd`)
* The editor completes in the value of an attribute: the fields that aren't written yet in `@cli.Arg(|` or
  `@json.Field(|`, and the values of an enum after `naming: .`. A `.` for a field of an optional enum, e.g
  `naming: ?Naming`, completes its values too (`tools/linux/check_lsp.py`)

## Update v0.25.0 - 22. Nov 2026

* `os.parseCliArguments<T>()`: the arguments of the command line, read into a struct whose members are the options.
  `botCount := 4;` is `--botCount 6` (or `=6`), a `bool` is a flag, an enum is given by the name of its value, an
  optional is null when it isn't given, a list gets a value each time, and other members are left alone.
  `@os.CliOptions(naming: .kebab)` names the options `--bot-count` (or `.snake`, `--bot_count`), and
  `@os.CliArg` on a member gives its `help`, a `short` letter, another `name` or `naming`, `required`, `positional`, `min` and
  `max`, or `skip`; `@os.CliOptions` on the struct gives what the program is `about`. `--help` prints the help, made
  from the struct. A mistake is an `os.CliError` that says what is wrong, e.g `--botCount is from 1 to 8, not 9` or
  `Unknown option '--bots' (did you mean --botCount?)`. `os.cliArgGiven(&options, &options.seed)` says if an option was
  given rather than having its default. `os.parseCliArgumentsFrom<T>(arguments)` reads given arguments, e.g in a test (`std/os/cli.sd`, `tests/std/cli.sd`, docs/standard_library.md)
* Attribute values on structs, e.g `@os.CliOptions(about: "...") Options :: struct {...}`, in `TypeStruct.attributes`,
  and `type.attribute(&value)` gets one (docs/reflection.md, `tests/attributes.sd`)

## Update v0.24.2 - 21. Nov 2026

* The language server checks a program on a thread after a change or a save, so it answers the editor meanwhile. Saving
  a file in VS Code waited for the check that had started when typing stopped, before it could format the file: with a
  check of 1.5 seconds, formatting on save took 1.6 seconds, and now 16 ms. Requests that need the index, e.g hover,
  wait for the check as before

## Update v0.24.1 - 21. Nov 2026

* `saad fmt` always lines up the members of a struct or union and the fields of a struct literal on lines of their own:
  the types (or values) start one space after the longest name, also when they weren't lined up before. Lines that
  start with an attribute are left out, and comment lines don't end the group (`tests/format/members.input`)

## Update v0.24.0 - 21. Nov 2026

* `saad fmt`: formats Saad code, so that all code looks alike. `saad fmt .` formats the `.sd` files of a folder and the
  folders in it, `saad fmt --check .` only lists the files that aren't formatted (and fails if there are any), and
  `saad fmt --stdout file.sd` writes the formatted file, e.g for an editor. Lines stay where they are; it sets the
  indentation (4 spaces), the spaces between tokens, blank lines, and keeps what was lined up lined up. It works on the
  tokens, not on the AST, so it is fast (the whole repository in 0.2 seconds) and formats code with errors of names and
  types. As only the space between tokens changes, it can't change what a program does: the formatted text is lexed
  again, and a file whose tokens would change is left as it is. See docs/formatting.md (`src/format.c`)
* The language server formats (`textDocument/formatting`): it runs `saad fmt --stdout` on the text the editor has, also
  when it isn't saved, and gives one edit of the lines that change, so the cursor stays. The VS Code extension (0.5.0)
  formats a Saad file every time it is saved, as it turns on `editor.formatOnSave` for Saad
* The code of the repository is formatted with `saad fmt`, and `tools/linux/runtests.sh` fails when it isn't

## Update v0.23.10 - 16. Nov 2026

* A call with too many arguments, e.g `math.min(1, a, b)`, is an error, "Too many arguments to 'min': wanted 2, got 3".
  It crashed the compiler, which read past the parameters of the function, and the build stopped with nothing printed
  (`tests/should_fail/too_many_arguments.sd` and `too_many_arguments_method.sd`)
* A fixed array of an enum declared further down, e.g `perks: [3]PerkKind` in a struct before `PerkKind :: enum {...}`,
  has the right size. The array was sized before the enum, as 0 bytes, so the members after it overlapped it, and
  copying the struct, also as an optional, lost the last values and the members after the array. An enum named before
  it is declared is now checked when its name is resolved, like a struct is (`tests/enum_arrays_in_structs.sd`)

## Update v0.23.9 - 15. Nov 2026

* A function with defers and many calls compiles fast again. Every place that can throw, i.e every call of a Saad
  function, got its own copy of all the active deferred statements, and every call in those copies a copy of the defers
  below it, so the code grew with the calls times the defers, and again with each defer that calls something. main of
  aov, with six defers, was 324000 lines of IR, and the build took ten seconds (1.4 s of IR, 8.8 s of x64 codegen). A
  throw now jumps to blocks that run the defers, one each, which every throw with the same defers active shares
  (`unwind_block()` in `ir_lower.c`): main is 2300 lines, and aov builds in 0.3 seconds. What runs, and in which order,
  is as before. `tests/defer_unwind.sd` checks it, also for a deferred statement that throws, a try with defers inside
  and outside of it, blocks next to each other and loops

## Update v0.23.8 - 15. Nov 2026

* `collections.PriorityQueue<T>`: a binary heap that gives its values back smallest first, by the operator `<` of their
  type, e.g the open list of a path search. `push`, `pop`, `tryPop`, `peek`, `count`, `isEmpty`, `clear` and `free`
  (`std/collections/priority_queue.sd`, see docs/standard_library.md)
* `string.toInt()` and `string.toFloat()`: the number a text is, as a `?i64` or `?f64`, or empty when it isn't one, e.g
  `args[1].toInt() ?? 4`. `toInt` takes a sign and `_` between digits, and is empty for a number too big for an `i64`
* `list.removeWhere(f)`: removes the values of a list that a function is true for, in place and keeping the order of the
  rest, e.g `effects.removeWhere(e => e.timeLeft <= 0)`, and gives how many it removed
* raylib: `BeginTextureMode` takes a `RenderTexture`, as in raylib. It was declared with a `Texture`, which is smaller,
  so drawing into a render texture didn't work

## Update v0.23.7 - 15. Nov 2026

* `string.lastIndexOf(str)`: the last index at which a string is found, or -1, e.g `"step_2".lastIndexOf("_")` is 4

## Update v0.23.6 - 15. Nov 2026

* A constant of a namespace is a constant again where one is needed, e.g `cars: [game.MaxCars]Car` or `[Cells]f32` of a
  `use`d namespace. The constant evaluator didn't follow the qualified name to the constant, so the size of the array was
  an error ("must be an integer constant"), and an array of size 0 before v0.23.5. The value of a constant is evaluated in
  the scope it is declared in, so `Cells :: MaxBodies * Rows` of a namespace works from another one, where a name of it
  that isn't seen there could make the compiler crash

## Update v0.23.5 - 15. Nov 2026

* A struct that holds a fixed array of a struct declared further down, e.g `Traffic :: struct { cars: [8]Car; }` before
  `Car :: struct {...}`, had a size of 0: the size of the array was taken from its elements before they had one, so the
  cars were written over other memory. `check_struct_members()` now sizes the struct of the elements first, like it does
  for a member that is the struct itself, and works the size of the array out again. A struct that holds an array of
  itself is an error, as it has no size
* A short lambda whose parameter is a struct declared further down, e.g `traffic.cars.countWhere(car => car.isActive)`,
  stopped the compiler with "Not implemented" in `resolve_type()`. Such a struct is checked when it is reached, like a
  struct that is named further down is
* The number of values of an enum is a constant again, e.g `textures: [Pickup.count]Texture` (examples/breakout), which
  was an array of size 0. The size of an array that isn't an integer constant is an error, where it was taken as 0
* `math` has helpers of its own: `Pi`, `Tau`, `min`, `max` and `clamp` for any type that can be compared with `<`, and
  `lerp`, `inverseLerp`, `moveTowards`, `sign`, `toRadians` and `toDegrees`. examples/breakout uses them instead of its own
* A program on Windows that called one of the C99 functions of `math`, e.g `fabsf`, `roundf`, `trunc`, `cbrt` or `hypot`,
  didn't start, without a message: they were bound to `msvcrt.dll`, which is older than C99 and doesn't have them, and
  Windows doesn't start a program that imports a function its DLL doesn't have. They come from `ucrtbase.dll` now, the
  Universal C runtime of Windows 10 and later. `fabsf`, `hypotf`, `ldexpf`, `frexpf`, `isnan`, `isinf`, `isfinite`,
  `isnormal` and `signbit` are macros or inline functions in Windows' headers and in no DLL, so they are written in
  Saad. `math.abs` of an `f64` was bound to C's `abs` of an `int`, and gave back what it was given. The Linux shim has the
  rest of the functions of `math`
* `fmt.fixed(value, decimals)` prints a float with that many decimals, rounded, e.g `fmt.print("% s", fmt.fixed(12.345, 1))`
  prints `12.3 s`, without memory of its own. `StringBuilder.addFixed(value, decimals)` adds one
* `raylib`: `ConfigFlags` is an `enumflags`, e.g `SetConfigFlags(.msaa4xHint | .windowResizable)`, which `SetConfigFlags`,
  `SetWindowState`, `ClearWindowState` and `IsWindowState` take, where they took a `uint`

## Update v0.24.0 - 16. Nov 2026

* The auto-cast `xx` is removed from the language. A cast says its type with `as`, e.g `n as i32` instead of `xx n`, so
  what is converted to what can be read where it is written. `xx n` is an error that says so, and `xx` is a name like any
  other. The tests, `examples/breakout` (which compiles again) and the keyword lists of the editor and of
  `dbms.postgres.generate` don't have it anymore

## Update v0.23.4 - 15. Nov 2026

* Language server: the methods on slices, e.g `filter`, `map` and `sort`, go to their declaration in
  `std/prelude/slices.sd`, have a hover and are colored, where a call of one had nothing. Completion after a call of one,
  e.g `xs.filter(f).`, offers the members of what it gives (a `List`), and a list, or another collection, is offered the
  methods on slices too
* Completion and signature help after an array literal, e.g `[1, 2, 3].map(f).`, where the type of the literal comes from
  its elements, like the compiler gives it

## Update v0.23.3 - 15. Nov 2026

* A statement without its `;` is kept when it clearly ends there, i.e the next token is on a later line or is the `}`
  of its block: the mistake is reported, and the statement is checked as if the `;` was there. The names in it stay in
  the index, so go to definition, hover and colors still work on the line that is being written, which was skipped
* Variables of a file with a statement that was skipped after a syntax error aren't warned about as unused, as the
  skipped statement may be what used them
* Signature help stays while an argument is being written that is a string, e.g `print("% is |`, a struct literal or
  an array, where it was gone, and a named argument, e.g `newline: |` of `print`, marks its parameter, also after a
  variadic one

## Update v0.23.2 - 15. Nov 2026

* `value()` of an empty optional throws a `Panic` with a message of its own, "value() of an empty optional. Check
  hasValue() first, or use valueOr() or ??", instead of "Assertion failed", with the place of the call in its trace.
  `panicEmptyOptional()` of `std/prelude/errors.sd` makes the message, so `collections.sd` needs no string of its own
* Language server: after the name of an enum, e.g `Status.`, completion offers its values and what every enum has:
  `count`, `names`, `values` and `from(n)`, with their types

## Update v0.23.1 - 14. Nov 2026

* `as` binds looser than the unary operators: `*p as i64` is `(*p) as i64` and `*(p as *i8) as i64` is the byte at `p`
  as an `i64`, where it was `*((p as *i8) as i64)`. It still binds tighter than the binary operators, e.g `3 * a as i64`
  is `3 * (a as i64)`, and casts can follow each other, e.g `2.5 as int as f64`. See `docs/numbers.md`

## Update v0.23.0 - 14. Nov 2026

* The address of a literal: `p := &Point{1, 2};`, `length(&Point{2, 3})`, `q: *Point = &{3, 4};` (the type comes from the
  pointer that is wanted), and `&5`, `&"text"`, `&true`, `&.green` and `&[1, 2, 3]`. The literal is a hidden variable of the
  function, there until it returns, so returning its address is an error, and taking it in a loop, where it is the same
  variable each time around, is a warning that points to `new`. See `docs/safety.md`
* `break` and `continue` after the first loop of a function, outside of any loop, were taken as inside it. They are an
  error now

## Update v0.22.3 - 14. Nov 2026

* A global optional that starts with a value, e.g `count: ?int = 5;`, started empty: the value was written over the
  memory of the optional instead of into its value, without setting it present. `write_constant()` in `ir_lower.c` now
  writes a `T` for a `?T` like `wrap_in_optional()` does when the program runs

## Update v0.22.2 - 14. Nov 2026

* Structs and enums declared in a function or a block are types of their own. Two functions with a struct `P` each got
  the same type information, so one printed with the members of the other, a local `P` that hid a `P` of the file made
  the program crash, and a struct of a generic function was one type for every instance. Each local type now has an
  identity of its own (`local_identity` of the type, e.g `P#3`), which the type information is made by, and keeps its
  name, e.g in `typeof` and `print`. A mismatch of two types with the same name says where each is declared
* `TODO.md` lists only what is still open

## Update v0.22.1 - 14. Nov 2026

* Language server: an operator of the program, e.g the `+` of `a + b` of two `Vec2`, is colored apart from the operators of
  the language (a semantic token `operator` with the modifier `overloaded`, which VS Code colors like a function), and go
  to definition on it opens its declaration, like C#. Find references and hover work on it too, and the outline lists it
* A type of the program named like a type parameter of the standard library, e.g a struct `V` and the `V` of
  `Map<K, V>`, was an error inside the prelude ("Type parameter 'V' shadows the type 'V'"). Only a type of the generic's
  own file or namespace is shadowed

## Update v0.22.0 - 14. Nov 2026

* Operators of your own: `operator + :: (a: Vec2, b: Vec2) -> Vec2 { ... }` declares `+` for two `Vec2`, and `a + b` calls
  it. `+ - * / %`, `-v`, `< <= > >=` and `==` (with `!=` its opposite) can be declared for structs, enums and newtypes, and
  `+=` and the other compound assignments use them. The operator is picked by the exact types of the operands, and a number
  written in the program fits a parameter of a number type, e.g `v * 2`. See `docs/operators.md`
* `raylib`: the functions of raymath, in `std/vendor/raymath.sd` (`Vector2Add`, `MatrixMultiply`, `QuaternionSlerp`, ...,
  all 143 of raymath 2.0 of raylib 5.5, which `raylib.dll` has), and operators and methods for `Vector2`, `Vector3`,
  `Vector4`, `Quaternion` and `Matrix` that call them, e.g `position += speed * dt` and `v.length()`. `Quaternion` is a
  newtype of `Vector4`, as `q1 * q2` is a rotation
* `tools/linux/check_raymath.sh` runs `tests/raylib/` on Linux, with `raymath.h` (now in `packages/raylib/include`) compiled
  with the calling convention of Windows

## Update v0.21.0 - 10. Nov 2026

* `net.http`: a worker answers all the requests of a round of events first and writes their responses after them. A
  write runs the network stack of the system, which took the caches of the processor from the handlers, so handlers
  that run back to back are faster: the mix of `examples/feed` went from 24,600 to 36,000 requests a second on one core
  (32,000 with 4 processes), and a `/feed` query from about 32 µs to 22 µs of SQLite. The reads of `stopping` take
  the lock of the server once per round instead of once per request
* Faster: `json` finds the characters of a string that need an escape 8 bytes at a time, and `fmt`'s `addUInt64` writes
  its digits at once. `dbms` reads the names of the columns once per query, and `dbms.sqlite` gives the text of a value
  from its cell instead of a list made for each query. `web` gives a `string` parameter of the path or the query as it
  is, without making it JSON and reading it back

## Update v0.20.0 - 10. Nov 2026

* An array literal has the type of its first element that has a type, and its untyped numbers get it too:
  `K :: [0xdeadbeef as u32, 0xfefefe, 0xcecece]` is a `[3]u32`, without a cast for each. When no element has a type,
  the numbers are `int`, or `float` when one of them is a float, e.g `[1, 2.5]`
* `examples/`: a tutorial of Saad in 28 small lessons, see `examples/README.md`

## Update v0.19.0 - 9. Nov 2026

* `net.http`: the server is event loops. Each worker is a thread with a `net.Poller` (epoll on Linux) of its own
  connections, on non-blocking sockets, and answers the requests it reads itself, so nothing is handed between
  threads. An idle connection costs no thread and keeps no buffer. On one core, a short response went from 82,000 to
  163,000 requests a second over 100 connections, and from 45,000 to 88,000 over 5,000 (`wrk`), with 5 MB of memory
  instead of 25 MB
  * `server.reusePort`: more processes can listen at the same port (Linux). `server.maxConnections` of each worker
  * The server raises the open file limit of the process, for many connections
* `net.Poller`: waits for many non-blocking sockets at once, epoll on Linux and `WSAPoll` on Windows.
  `listener.tryAccept()`, `conn.tryRead()`, `conn.tryWrite()`, `setNonBlocking()`, `setNoDelay()`,
  `net.listen(address, reusePort: true)` and `net.raiseOpenFileLimit()`
* `dbms.sqlite`: the SQLite driver. Parameters are `?` or `$1`, numbers and texts are bound by their type, and each SQL
  is prepared once per connection and used again. See `docs/dbms.md`
* `crypto`: SHA-256 and HMAC-SHA256. `jwt`: JSON Web Tokens signed with HS256, made and verified
* `examples/feed`: the API of the $12 server challenge (a feed of posts on SQLite), with `web`, `dbms.sqlite` and
  `jwt`, and the scripts to submit it. About 21,500 requests a second of the challenge's mix on one core
* Faster: `json` writes a struct from a plan worked out once per type, and strings in runs; `dbms` reads integers and
  strings of a driver that gives them by type (`Driver.integer`, `Driver.text`) without texts to parse or count
* Errors: when all results but the error are taken, the error is thrown, e.g `post, found := conn.queryOne<Post>(sql)`
* `web`: endpoints at paths of their own, e.g `@web.endpoint(.get, path: "/posts/{id}")`, with parameters from the
  `{segments}`. `authorize: true` and `app.onAuthorize(hook)`, which runs before the parameters are read.
  `app.useJson(json.SnakeCase)` for the names of results and parameters. `app.errorKinds = false` for
  `{"error": message}`, and `app.setMessage(kind, message)`, also for the errors of the app itself, which have kinds
  of their own: `web.MalformedJson`, `web.MissingParameter`, `web.InvalidParameter`, `web.NoEndpoint`,
  `web.MethodNotAllowed` and `web.InternalError`
  * Changed: a 500 doesn't tell its message, also when it isn't a `Panic`, and the error is written to stderr.
    `onStart` and `onFinish` also run for a request whose parameters are wrong

## Update v0.18.0 - 8. Nov 2026

* The package `errors` makes errors: `errors.make("no user %", id, kind: NotFound, cause: err)` has the message in a
  format, like `fmt.sprint`, so `newError(fmt.sprint(...))` is one call. Without values the message is as written, so
  a `%` in a text from elsewhere stays. `errors.wrap(err, "loading %", path)` says what was being done, with `err` as
  the cause and of its kind. Changed: `fmt.errorf` is `errors.make`, and the standard library uses it
* Error types of their own: a struct with `@embed base: Error;` and what a catch needs, e.g the SQL of a query.
  `errors.typed(QueryError{sql: sql}, "the query failed: %", reason)` makes one, which is an `error` where one is
  wanted and can be thrown. Functions still give and take `error`
  * The type is the kind: `err.is(QueryError)`, also of the causes
  * `q, ok := err as *QueryError` gives it back, like the cast of an interface, also from the causes, and
    `q := err as *QueryError` throws a `Panic` when there is none
  * `switch e in err { case *QueryError { ... } case *Timeout { ... } else { ... } }`: a case for each error type,
    with `e` of that type, also for a cause. A null error, and the rest, go to the `else`
  * A struct that doesn't embed `Error` gets a hint that says to
* An error that nothing catches is reported with its causes, each after `caused by`
* `docs/errors.md` has the rules: what is taken and what is thrown, that any function can throw, and when a function
  should give an error and when it should throw

## Update v0.17.0 - 8. Nov 2026

* `Allocator` is an interface with the methods `allocate`, `resize` and `deallocate`, which are told the size and the
  alignment. Any type with them is an allocator, and all memory of the standard library goes through one, so an
  allocator of a program or a library works with lists, strings, `json`, `dbms` and the rest. See `docs/allocators.md`
  * Changed: an allocator is a value of the interface, not a `*Allocator`: `list.allocator = &arena`,
    `new(Point, &arena)`, `mem.setAllocator(&arena)`. `arena.allocator()` gives `&arena` as an `Allocator`
  * Changed: `mem.resize(p, oldSize, newSize)` and `mem.free(p, size)` take the size, and `mem.delete(p)` frees a
    `new(T)`. `freeMemory` and `resizeMemory` too
  * An alignment: `mem.allocate(size, allocator, align)`, e.g 64 for a cache line. The heap and arenas give it
  * `allocators.Arena` has no header before each block any more, and grows its last block where it is
  * `allocators.Pool`: blocks of one size, given back one by one and given out again, e.g for the nodes of a tree
  * The allocators of their own are in the namespace `allocators` (`std/allocators`), a file for each:
    `allocators.Arena` and `allocators.Pool`. Changed: `mem.Arena` is `allocators.Arena`. `mem` has the functions that
    use them, e.g `mem.allocate`
  * The prelude is in layers, and a file of it only uses the layers below it, see `docs/standard_library.md`. The
    `Allocator` interface, the heap and the allocator of the thread are in `std/prelude/allocator.sd`, at the bottom,
    as `List`, `Map` and `new` are built on them. `errors.sd` has only errors: the blocks of the `@threadLocal` globals
    are in `thread_blocks.sd`, and the memory of `--check-memory` in `allocator.sd`
  * A thread frees its start with the heap it came from, instead of C's `free`

## Update v0.16.0 - 8. Nov 2026

* Interfaces: `Shape :: interface { area :: method () -> f64; }`. A type is one when it has the methods, without
  naming the interface, and a pointer to it becomes one: `describe(&c)`. An interface value is the pointer and a table
  of the methods of its type, so it never copies or allocates, and the values don't grow. See `docs/interfaces.md`
  * `circle := s as *Circle` throws a `Panic` when it is another type, `circle, ok := s as *Circle` doesn't, and
    `switch v in s { case *Circle { ... } else { ... } }` has a case for each type
  * Constraints of type parameters: `totalArea :: <S: Shape>(shapes: []S)`, checked at the call, with direct calls
  * Generic interfaces: `Source :: interface <T> { next :: method * () -> ?T; }`
  * The collection protocol is the interfaces `Iterable<T>`, `Growable<T>`, `Indexable<K, V>` and `Keyed<K, V>` of the
    prelude, so a function can take any collection, e.g `total :: (xs: Iterable<int>) -> int`, and `for x in xs`
    works on it
  * The errors say why a type isn't an interface, e.g `Circle isn't a Shape: it has no method 'name'` and
    `c is a Circle, not a pointer: pass &c to share it as a Shape`

## Update v0.15.0 - 7. Nov 2026

* `saad build --check-memory` finds uses of the memory of arenas that were cleared or freed: they throw a `Panic`, e.g
  `Use of freed memory: entry.key points into an arena that was cleared or freed`. It finds e.g a cache of a server
  that keeps memory of a request, which is cleared after the response. Without it, the cache gives the data of
  another request. See `docs/check_memory.md`
* `#if CHECK_MEMORY { ... }` for code of that build only
* Errors and their traces are on the heap, so an error thrown out of an arena, e.g of a request, outlives it. Before,
  its trace kept the allocator of the arena, which could be gone

## Update v0.14.2 - 7. Nov 2026

* A null pointer that is dereferenced throws a `Panic` instead of crashing the program: a member of it
  (`user.manager.name`, also a write), `*p` and `p[i]`. The message names the pointer, e.g `Null pointer dereference:
  user.manager is null`, and the trace has the place, so a web server answers with a 500 and goes on, like for an
  index out of bounds. `saad build --unchecked` leaves the checks out, with the bounds checks

## Update v0.14.1 - 4. Nov 2026

* An endpoint of `web` can have defaults, e.g `listPosts :: (session: *Session, page := 1)`: a parameter that isn't
  sent gets its default. Without a default, or an optional type, it is a 400 as before. A default that is computed,
  e.g `size := pageSize()`, is an error of `newApp`
* `attributedFunctions()` has the defaults of the parameters: `hasDefault` and `defaultValue`

## Update v0.14.0 - 3. Nov 2026

* The http server keeps connections alive without keeping a worker: the thread of `serve()` waits for the idle
  connections with `net.Poll` (`poll`, `WSAPoll`) and gives a connection to a worker when a request comes. Before, 8
  idle connections held all 8 workers of a 4-core computer. `server.idleTimeout` closes connections that wait too long
* `tools/bench/web_bench.sd`, a load test: on 4 cores, 330k requests/s for 4 clients of a handler, 78k for 32 clients
  of an endpoint, also with 64 idle connections open
* `web.newApp` checks that the parameters of the endpoints can come from JSON and their results can be written as JSON
* `net.Poll` waits until one of many sockets can be read
* Constants: `|`, `&`, `^`, `%`, `<<` and `>>` are folded, and an untyped constant takes the number type of a struct
  member when it fits

## Update v0.13.3 - 3. Nov 2026

* The generator of `dbms` is a library: `postgres.EntityGenerator`, which a project calls from a `generate.sd` of its
  own, instead of the program `std/dbms/tools/generate.sd`, which is gone. It takes the connection string, folder,
  schema and namespaces, and names of your own: `typeNames` for the struct of a table or an enum, `relationNames` for a
  relation method (by `table.method`), and `skip` for tables that are left out
* The generated files say in their first line that they are generated, and from which schema. A relation method has
  the name of its foreign key as its comment, and `dbLink` has none

```odin
generator := postgres.EntityGenerator{connectionString: "host=localhost dbname=shop", folder: "db"};
generator.typeNames["people"] = "Person";
generator.run();
```

## Update v0.13.2 - 3. Nov 2026

* `examples/blog` is a backend: 13 tables, endpoints with `web` for posts, comments, likes, follows, bookmarks, series,
  moderation and a newsletter, a pool of connections, and readers who log in with a token. `demo.sd` calls it over
  HTTP, and `tour.sd` is the tour of `dbms` that `main.sd` was
* A GET parameter of `web` that is a `?string` is taken as it is, like a `string`
* The generator keeps `series` as it is, instead of `Sery`

## Update v0.13.1 - 3. Nov 2026

* The allocator of the thread: a null allocator, e.g of `new(T)`, a string, `fmt.sprint`, a list, `json` or `dbms`,
  means it. It is the heap, and the http server sets it to the arena of the request while a handler or an endpoint
  runs, so what they allocate, also the results of endpoints, is freed after the response. What lives longer is given
  `mem.heap()`. `mem.setAllocator` and `mem.allocator` set and read it
* Lists, maps, `StringBuilder` and `bytes.Buffer` keep the allocator of their first memory
* `dbms.Pool`: connections for many threads, e.g `pool.get()` in `onStart` and `pool.put()` in `onFinish`

```odin
pool := dbms.newPool(postgres.connect, connectionString, 8);
session.conn = pool.get();
pool.put(session.conn);
```

## Update v0.13.0 - 3. Nov 2026

* `web`: endpoints, a backend whose API is its functions. `@web.endpoint` (POST) or `@web.endpoint(.get)` on a
  function makes it callable at `/prefix/name`, with its parameters from JSON or the query, and its result as JSON.
  Its first parameter is a session of the program, which embeds `web.Session`, new for each request. Errors become
  JSON with a status from their kind, e.g `web.NotFound` is 404
* `attributedFunctions()` has the parameters and results of each function, and `invoke(arguments, results)` to call
  it without knowing its type. `json.encodeAt` and `json.assignAt` write and read values of a type known at runtime
* `http.Request` has its `server`

```odin
@web.endpoint(.get)
getPosts :: (session: *Session, authorId: int) -> [..]Post { ... }

app := web.newApp<Session>("/v1");
app.listenAndServe(":8080");      // GET /v1/getPosts?authorId=2
```

## Update v0.12.1 - 3. Nov 2026

* `thread.spawn` takes the argument with its type: `thread.spawn(work, &job)` for `work :: (job: *Job)`, not a `*void`.
  `thread.start(function)` runs a function without an argument
* `http.Mux` is `http.Router`, e.g `router.handle("GET /posts/{id}", showPost)`

## Update v0.12.0 - 3. Nov 2026

* `net`: TCP over IPv4: `net.listen`, `accept`, `net.dial`, `read`, `write`, timeouts and `net.resolve`, on
  Windows and Linux. The bindings in `net.sys` are typed: the structs of the headers are written out
* `net.http`: an HTTP/1.1 server with a router, `mux.handle("GET /posts/{id}", showPost)`, on a pool of threads, with
  keep-alive and chunked bodies, and a client, `http.get(url)`. A handler that throws gives a 500
* A function value can be compared with `null`, e.g `if mux.notFound != null`
* A keyword before a `:` is a name, e.g a member `method: string;` or `Request{method: "GET"}`
* Constants: a cast to an integer type keeps the type and wraps like at runtime, `~` is folded, and
  `0xFFFF_FFFF_FFFF_FFFF` fits a `u64`

```odin
mux: http.Mux;
mux.handle("GET /hello/{name}", hello);
http.listenAndServe(":8080", &mux);
```

## Update v0.11.0 - 3. Nov 2026

* Several values are given to places that exist: `n, err = conn.read(buffer);`, `a, b = b, a;` (it swaps),
  `p.x, xs[i] = 1, 2;`. `_` leaves a value out
* `#if`: code for some targets only, e.g `#if OS == .windows { ... } else #if OS == .linux { ... }`, at the top of a
  file and in blocks. What a branch declares is in the scope around it. Completion offers `OS`, `ARCH` and their
  values, and the VS Code extension (0.3.1) highlights them. See `docs/compile_time_if.md`
* `@threadLocal` on a global variable: each thread has its own. The error that is being thrown is one
* `thread`: `spawn` and `join`, `Mutex`, `Condition`, `WaitGroup`, `sleep` and `processorCount`, on Windows and Linux
* `bytes.Buffer`: bytes written at the end and read from the front, e.g a line or the headers of a request at a time
* Attribute values on functions and methods, e.g `@Route("POST", "/posts")`, listed by `attributedFunctions()`. Fixed:
  an attribute value that gave a member with a default, e.g a string, got the default
* A Saad function says in `eax` if an error left it, so the check after a call doesn't read memory. Programs that make
  many calls are a bit faster

```odin
import thread;

group: thread.WaitGroup;
group.add(2);
a := thread.spawn(work, &first);
b := thread.spawn(work, &second);
group.wait();
```

## Update v0.10.3 - 3. Nov 2026

* Language server, completion: the namespaces of the standard library that a file doesn't import are offered too, and
  choosing one, or a name of one (`fmt.pr`), adds `import fmt;` to the file. A function or method is completed with its
  parentheses, with the cursor between them and its signature shown when it has parameters
* A missing `;` marks the token it should come after. It marked the token before that, e.g `+` of `x + 1`. A call
  without its `;`, e.g `print(y)`, said "Invalid start of statement", and `return` before a `}` "Invalid start of
  expression"

## Update v0.10.2 - 3. Nov 2026

* Language server: the names in a generic that nothing instantiates go to their declarations and have hovers, e.g the
  methods of `dbms.KeyedTable` when `std/dbms/table.sd` is open. A generic is only checked for its instances, so the
  index checks the others with stand-in types, named like the type parameters (`T`)
* The `throws` hints after the calls whose error isn't taken are removed, as there were many of them
* The VS Code extension is version 0.3.0, so it is installed again with the highlighting of `try`, `catch` and `throw`

## Update v0.10.1 - 3. Nov 2026

* A condition is a `bool`. A pointer isn't one anymore: `if p { }`, `while node { }`, `!p` and `assert(p)` are compile
  errors, the same as for errors. Write `p != null` or `p == null`
* `c.string`: the type of a string of C, a struct of the pointer to its bytes, passed to C like a `*u8`. The bindings
  of `c`, `os.windows`, libpq and raylib take and give it where C has a `char *`, so `myFunction :: (str: c.string)` says
  that it wants the 0 at the end. A string literal is one where one is wanted. It has `isNull()`, `length()`,
  `toString()` and `free()`, and `s.toCString()` makes one of a string. Changed: `toCString` gave a `*u8`, and
  `fromCString(p)` is now `c.string{p}.toString()`. `xx "text"` for C isn't needed anymore
* `dbms.Driver` takes and gives `c.string`s

```odin
cs := name.toCString();
DrawText(cs, 10, 10, 20, WHITE);
cs.free();
title := getenv("TITLE").toString();
```

## Update v0.10.0 - 3. Nov 2026

* Errors: `error`, a value that says what went wrong and where, with a stack trace. The caller decides: an error that
  is taken is a value, and one that isn't is thrown, up to a `try` and `catch`. `throw err;` throws one, and a
  division by zero throws a `Panic`. An error that nothing catches ends the program with its message and trace. The
  language server shows `throws` after the calls whose error isn't taken. See `docs/errors.md`

* `json` (`decode`, `decodeInto`, `parse`) and the file functions of `os` (`readFile`, `writeFile`, `appendFile`, `makeDir`,
  `removeFile`, `renameFile`) give errors, of the kinds `json.DecodeError`, `os.NotFound` and `os.IOError`. Changed: they
  gave strings and bools. An error can't be a condition (`if err`), as it reads the other way round: write `err != null`
* Panics: an index outside of an array, a slice, a list or a string, and an `assert` that fails, throw a `Panic`
  instead of reading past the end or ending the program. `saad build --unchecked` leaves the bounds checks out. They
  found that `"abc".startsWith("abcd")` read past the end of the string
* `dbms` gives `error`s instead of strings, of the kinds `dbms.DatabaseError`, `dbms.QueryError` and `dbms.NoLink`, so
  `posts := db.posts.all();` throws when the database fails. The blog example has no error checks anymore

```odin
config, err := readConfig(path);     // a value
config := readConfig(path);          // thrown when there is an error

try {
    post := db.posts.get(id);
} catch (err) {
    if err.is(NotFound) { ... }
}
```

## Update v0.9.11 - 2. Nov 2026

* `defer`: a statement that runs when its block is left, also by `return`, `break` and `continue`, the last one first

```odin
p := mem.allocate(64);
defer mem.free(p);
```

* `return f()` of a call that gives several values, e.g `return divide(a, 2);` in a function returning `(int, string)`
* Changed: in a format of `fmt`, `\%` is a `%`, and `%%` is two values. A `%` after the last value stays a `%`

## Update v0.9.10 - 2. Nov 2026

* Numbers in hex, binary and octal, and with `_` between digits: `0xdeadbeef`, `0b0001_0111`, `0o755`, `1_000_000`
* Changed: a number with a leading zero is decimal, `010` is ten (it was an octal 8, like in C)

## Update v0.9.9 - 2. Nov 2026

* `enum flags`: options in one value. The values are 1, 2, 4, ..., combined with `|`, `&`, `^` and `~`, and have
  `has`, `hasAny`, `with`, `without` and `isEmpty`. `fmt` writes `.verbose | .color`, and `json` a list of names.
  The runtime's `Type.flags` is one (`TypeFlags`). See `docs/enums.md`

```odin
Options :: enum flags { verbose, color, quiet }
o := Options.verbose | .color;
o |= .quiet;
if o.has(.quiet) { ... }
```

* `new(T)`, `new(T, allocator)` and `new value` make one value in memory from an `Allocator` (the heap when there
  is none), with the defaults of its type, e.g `p := new(Player, &allocator)`. `mem` has `allocate`, `resize`,
  `free`, `copy`, `set` and `equal`, and the standard library uses them and `new` instead of `malloc`, `calloc`,
  `realloc`, `memcpy` and `memset` of C
* The methods of `char`: `isDigit`, `isLetter`, `isLetterOrDigit`, `isUpper`, `isLower`, `isSpace`, `isHexDigit`,
  `isAscii`, `toUpper`, `toLower` and `digitValue`
* Changed: no implicit `it` in `for` loops. A loop names its value, e.g `for x in xs`; `for 0..10 { ... }` still
  loops without one
* Changed: `|`, `^` and `&` bind tighter than the comparisons, like Rust and Go: `x & 1 == 0` is `(x & 1) == 0`
* Fix: a struct with a member of an enum that is declared below it had the wrong size

## Update v0.9.8 - 2. Nov 2026

* `time.Time`, like Go: `time.now()`, `time.date(...)`, `t.year()`, `t.add(90 * time.Minute)`, `t.addDate(0, 1, 0)`,
  `t.sub(u)`, `before`/`after`, `t.format("2006-01-02 15:04")`, `time.parse(text)` and offsets. `fmt` prints it as
  RFC 3339 text, and `json` writes and reads it as a string. See `docs/standard_library.md`
* Changed: `time.now()` gives a `time.Time`. The high resolution clock is `time.clock()`, and `time.unix()` is
  `time.now().unix()`
* `dbms`: relations from the foreign keys, like the navigation properties of Entity Framework. For `posts.author_id`,
  the generator gives a `Post` the method `author()` and an `Author` the method `posts()`, a query. Rows that are
  tracked already are given again instead of copies. See `docs/dbms.md`

```odin
author, err := post.author();
published, err2 := author.posts().where(p => p.status == .published).orderBy(p => p.title).all();
```

* `@Hidden` on a member leaves it out of `fmt`, `json` and `dbms`
* `dbms` reads `timestamptz`, `timestamp` and `date` columns into `time.Time`, and the generator writes them so. In
  queries, `after`, `before` and `equal` of times are comparisons, and `?.` works on a column that can be `NULL`:
  `db.posts.where(p => p.publishedAt?.after(since) ?? false)`
* Fix: a constant folded from a typed constant, e.g `Minute :: 60 * Second` with `Second :: 1000000000 as i64`, was
  checked as an `int`

## Update v0.9.7 - 2. Nov 2026

* Short lambdas: `x => expr`. The types of the parameters come from where it is used, and the result type from the
  expression. See `docs/generics.md`

```odin
adults := users.filter(u => u.age >= 18).map(u => u.name);   // a [..]string
total  := prices.reduce(0.0, (sum, p) => sum + p);
double: (int) -> int = x => x * 2;
```

* A struct literal without a type that names each member is an anonymous struct, where no type is wanted. Its type
  is made of the names and the types of the values, so literals with the same members have the same type, also
  the same as a written `struct { ... }`

```odin
ada  := {name: "Ada", age: 36};                       // a struct { name: string; age: int; }
rows := users.map(u => {name: u.name, older: u.age + 1});
```

* Expression trees: a short lambda given for an `Expr<F>` is the tree of what it does, for a library to read, e.g to
  make SQL of. It can use the variables around it, as their values are put in the tree. See `docs/expression_trees.md`

```odin
where :: (f: Expr<(User) -> bool>) -> string { ... f.root ... }
where(u => u.age >= minAge && u.name.startsWith("A"));
```

* Function types can be type arguments, e.g `Expr<(User) -> bool>`
* `dbms`: queries with lambdas, like LINQ. The lambdas are made into SQL, and the values they use are parameters.
  The rows of `all` and `first` are tracked like those of `get`. See `docs/dbms.md`

```odin
adults, err := db.users.where(u => u.age ?? 0 >= minAge).orderBy(u => u.name).limit(20).all();
ada, err2   := db.users.where(u => u.email == email).first();
rows, err3  := db.users.where(u => u.role == .admin).select(u => {name: u.name, email: u.email}).all();
```

* `examples/blog`: a blog on Postgres, from the schema and the code the generator writes of it, to creating, querying,
  changing and removing rows. It runs in `tools/linux/dbtests.sh`

## Update v0.9.6 - 2. Nov 2026

* Saving changes, like `SaveChanges` of Entity Framework: `create()` (a new row to fill in), `update` and `delete` of a
  table keep the change, and `db.saveChanges()` writes all of them in one transaction. When one fails, none are written
  and the error says which. What the database makes, e.g serial ids, is written back into the created rows. See
  `docs/dbms.md`

```odin
db := database.open(&conn);

ada := db.users.create();          // a new *User with the defaults
ada.name = "Ada";
bo, err := db.users.get(2);        // a *User, null when there is none. Tracked
bo.active = false;                 // so this is saved without an update
db.categories.delete("books");

err2 := db.saveChanges();          // BEGIN, the 3 changes, COMMIT
print("%", ada.id);
```

* Changed: tables don't write at once any more (`insert`, `update` and `delete` are gone), and `get` gives a pointer
  instead of an optional. The generated `Database` embeds a `dbms.Context`, and the tables are made with it
* The rows of `get` and `all` are tracked: `saveChanges` writes the columns that changed, without an `update`. Turn it
  off with `db.track = false`
* Creates of one table that follow each other are one `INSERT ... VALUES (...), (...) RETURNING *`

## Update v0.9.5 - 1. Nov 2026

* Embedding: `@embed` on a struct member lends its members and methods to the struct it is in, like Go's embedding or
  the `Ast *` of a C compiler, and a pointer to the struct is a pointer to what it embeds. See `docs/embedding.md`

```odin
Binary :: struct {
    @embed head: Ast;
    left, right: *Ast;
}

b.line = 3;         // b.head.line
b.describe();       // b.head.describe()
check(&b);          // check :: (node: *Ast)
```

* `std/db` is now `std/dbms` (namespaces `dbms` and `dbms.postgres`), so a program can call its database `db`
* A generator writes the tables of a Postgres database as Saad files: `entity/<row>.sd` with the struct of each row
  (`?T` for columns that can be `NULL`, the constant defaults of the database as the defaults of the members) and each
  enum, in the namespace `entities`, and `database.sd` with the types of the tables, `Database` and `open`, in the
  namespace `database`. See `docs/dbms.md`

```
saad run std/dbms/tools/generate.sd -- "host=localhost dbname=shop user=postgres" db
```

```odin
import database;
use entities;

db := database.open(&conn);
ada, err := db.users.insert(User{name: "Ada", role: .admin});   // with the id the database made
found, err2 := db.users.get(ada.id);                             // a ?User
users, err3 := db.users.all();
```

* `dbms.Table<T>` (`all`, `insert`, `count`) and `dbms.KeyedTable<T, K>` (and `get`, `update`, `delete` with a key of type
  `K`) work for any struct. The generated tables embed them, and the rows need no attributes
* `os.makeDir(path)`
* `saad run main.sd -- a b` gives the program the arguments after `--`, and runs it in the current folder instead of the
  folder of main.sd
* Fixes: a list of a private type couldn't be used in its own namespace ("The public function 'add' takes the private
  type"), a method that changes its receiver couldn't be called on a pointer stored in a read-only self
  (e.g `self.conn.query()`), and printing more than 4096 characters at once printed garbage in the Linux test harness

## Update v0.9.4 - 1. Nov 2026

* Optionals: `?T` is a `T` or nothing. A `T` or `null` can be given where a `?T` is wanted, and its value is read with
  `hasValue()`, `value()`, `valueOr(x)`, `??` and `?.`. See `docs/optionals.md`

```odin
User :: struct { name: string; age: ?int; address: ?Address; manager: *User; }

age := user.age ?? 0;                        // the value, or 0. The right side is only computed when it is needed
zip := user.address?.zip;                    // a ?int, empty when there is no address
boss := user.manager?.name ?? "nobody";      // ?. works on pointers too
if user.age == null { ... }
if user.age.hasValue() { print("%", user.age.value()); }
```

* `db` reads a column that can be `NULL` into an optional (`email: ?string`), and `json` reads and writes `null` as an
  empty optional. `fmt` prints the value or `null`
* Changed: `list.tryFirst()`, `list.tryLast()`, `map.tryGet(key)` and `xs.find(f)` give an optional instead of a value and a
  bool, e.g `ages.tryGet("bob") ?? 0`
* Types print as written: `?int` and `List<?int>` instead of `Optional<int>` and `List<Optional<int>>`
* A list inside a struct prints as its elements, e.g `tags: [1, 2]`
* Fixes: `typeof(T)` of a type parameter crashed the compiler, and the editor now completes after `?.`

## Update v0.9.3 - 1. Nov 2026

* Type arguments can be given at a call. A type parameter that is only in the return type is given that way

```odin
x := max<f64>(1, 2.5);
users, err := conn.query<User>("SELECT * FROM users WHERE age > $1", 30);
person, err2 := json.decode<Person>(text);
names := users.map<string>(nameOf);   // a method gets its own type parameters, not those of the receiver
```

* Methods can have type parameters of their own, also inside a generic struct

```odin
Box :: struct <T> {
    value: T;
    convert :: method <U> (f: (T) -> U) -> Box<U> { ... }
}
```

* `map`, `filter`, `reduce`, `find`, `findIndex`, `some`, `every` and `countWhere` on slices, arrays and lists. The type
  of a function argument is inferred, e.g `users.map(nameOf)` is a `[..]string`, and `map` and `filter` take an allocator

```odin
adults := users.filter(isAdult).map((u: User) -> string { return u.name; });
total  := prices.reduce(0.0, (sum: f64, p: f64) -> f64 { return sum + p; });
```

* A function type can leave out the names of its parameters: `(T) -> U`, `(int, string) -> bool`
* Changed: `conn.query<User>(sql)` gives the rows and `conn.queryOne<T>(sql)` gives the row, a found flag and the error,
  instead of filling a pointer. `json.decode<T>(text)` gives the value; `json.decodeInto(text, &value)` is the old
  `json.decode(text, &value)`
* Fix: a function literal checked after a call to a function that wasn't checked yet was taken for a global variable
  ("The start value of a global variable must be known when compiling")

## Update v0.9.2 - 1. Nov 2026

* `std/db`: run SQL against Postgres and read the rows into plain structs. Columns are matched to members by name
  (`createdAt` reads `created_at`), `NULL` columns go into pointers, and the parameters `$1, $2, ...` are sent
  apart from the SQL. See `docs/db.md`, which also has the plan for a generator and a typed query builder

```odin
import db;
import db.postgres;

conn, err := postgres.connect("host=localhost dbname=shop user=postgres");
users: [..]User;
err = conn.query(&users, "SELECT * FROM users WHERE age > $1", 30);
changed, err2 := conn.exec("DELETE FROM users WHERE id = $1", 7);
```

* The memory of the rows comes from `conn.allocator`, e.g an arena that frees a whole request at once. `mem.Arena`
  is ready to use as a zero value and gives an `Allocator` with `arena.allocator()`
* `db` doesn't know Postgres: a database is a driver, a struct of functions, so `std/db` can move to a repository
  of its own later
* Fixes: an unterminated string at the end of a file crashed the compiler, errors after a string over several lines
  had the wrong line, and `&p[-8]` (a negative index that is a literal) read the wrong memory

## Update v0.9.1 - 1. Nov 2026

* Characters: `'a'`, `'\n'`, `'\''` and `'\x41'` are the number of the byte. Where a number type is wanted they become it,
  e.g `ch == ' '` for a `u8`, and otherwise they are a `char`, which prints as the character

```odin
isDigit :: (c: u8) -> bool { return c >= '0' && c <= '9'; }

value := (ch - '0') as int;
switch c {
    case 'a'...'z' { ... }
    case '\n'     { ... }
}
```

* The StringBuilder is ready to use without `newStringBuilder`, and has `addLine`, `addRepeated`, `removeLast`,
  `endsWith`, `length` and `isEmpty`. `\%` in a format is a `%` (it was `%%`). `fmt.join(parts, ", ")` joins strings.
  `addAnyValue` is now `addValue`. See `docs/standard_library.md`
* Fixes: `sb.clear()` didn't empty the text, `sb.add()` leaked a list on every call, and a variadic parameter that got
  no arguments, as the last parameter, had a garbage count
* A char in a struct prints as `'a'`, so it can be copied back into a program
* The standard library and the language server use characters instead of tables of constants like `Quote :: 34;`

## Update v0.9.0 - 1. Nov 2026

* The compiler makes `out.exe` itself, with its own assembler and its own writer of Windows programs. nasm and gcc are no
  longer needed to compile a program, and they were the slow part: `lsp/main.sd` compiles in 0.18 seconds instead of
  2.6, where assembling and linking went from 2.5 seconds to 0.04. See `docs/backend.md`
* `saad build --debug` makes the program with nasm and gcc as before, with debug information for gdb
* An extern block names the DLL of its functions, e.g `extern "kernel32.dll" { ... }` and `extern "raylib.dll" { ... }`.
  `extern "C"` is the C runtime. A DLL of `packages/` is copied next to `out.exe`, e.g raylib.dll
* The runtime functions (comparing strings, failed asserts) are part of the program, so there is no runtime library
* The compiler can make a Windows program on Linux too

## Update v0.8.6 - 1. Nov 2026

* `fmt` prints values as they are written in Saad, so they can be copied back into a program:
  `Person{name: "Ada", age: 36}` instead of `Person{ name = Ada, age = 36 }`. Strings in structs, arrays and unions
  get quotes, and a union is printed like a literal of it, e.g `Shape{circle: Circle{radius: 2.000000}}`
* The language server works in the files of the standard library, e.g `std/json/encode.sd`. A file of the standard
  library is checked on its own, with its namespace
* The signature of a function shows a parameter with a default value as it is written, e.g
  `encode :: <T>(value: T, options := Options{})` instead of `options: ?`, and `newline: bool = true`
* A file's imports are checked before the other files of its namespace, which can use its declarations
* Fix: `std/mem.sd` used a variable in its own declaration

## Update v0.8.5 - 1. Nov 2026

* Completion of `.open` where the type is known: after `status == .`, `x = .`, `x: Status = .`, `case .`, `f(.` and
  `return .`, it gives the values of the enum or the variants of the union
* Completion of the fields of a struct literal that aren't written yet, e.g `Point{x: 1, |` gives `y`
* A block that is still open at the end of a file no longer makes the function it is in fail to check, and a line
  that is being written no longer takes the line below it into its error

## Update v0.8.4 - 1. Nov 2026

* The language server completes names: the fields and methods after `c.`, the declarations of a namespace after
  `fmt.`, the values of an enum after `Status.`, and the names in scope. It shows the signature of the call that is
  being written, and colors the names of the program by what they are (semantic tokens)
* `saad complete main.sd --at file:line:character` writes what can be written at a position, as JSON for an editor.
  See `docs/lsp.md`

## Update v0.8.3 - 1. Nov 2026

* The compiler goes on after an error. A statement with a syntax error is skipped, and so is one that fails to type
  check, and the next one is checked. So `saad build` reports the errors of the whole program at once, and the
  language server can still go to definition, find references and hover in code with errors
* One mistake gives one error: the names of a declaration with an error don't give more errors where they are used
* An unknown character is skipped, e.g `Unknown character 'ø'`, and a missing `}` is found at the next declaration,
  e.g `This '{' has no '}'`
* Fixes: `a := ;` is an error, a `for` or `return` at the top of a file is an error instead of a crash, returning too
  many values no longer crashes the compiler, and a long list of errors no longer overflows a buffer

## Update v0.8.2 - 1. Nov 2026

* A language server for Saad, written in Saad, in `lsp/`: errors while typing (also of unsaved text), go to
  definition, find references, hover, the outline of a file and workspace symbols. `lsp/vscode` is the extension for
  VS Code, with highlighting. Any editor with an LSP client can use it, see `lsp/README.md`
* `std/io`: bytes on stdin, stdout and stderr (`io.readLine`, `io.read`, `io.write`, `io.writeError`, `io.hasInput`)
* `os.output(command)` runs a command and returns what it wrote and its exit code. `os.args()` is the command line
* A function can use a constant that is declared below it, e.g `isLetter :: (c: u8) -> bool { return c >= A; }`
  above `A :: 65;`
* An untyped constant can be assigned to a smaller number type when it fits, e.g `bytes[0] = Quote;` for a `u8`, and
  one that doesn't fit is an error
* A type of a namespace can be a type argument, e.g `Map<string, fmt.StringBuilder>`
* A function of a program can be called like a C function the standard library uses, e.g `exit` or `malloc`. Before,
  the standard library called the program's function instead
* `saad index` gives a function the range of its body, and a variable at the top of a file is a `global`

## Update v0.8.1 - 1. Nov 2026

* `saad check main.sd` type checks a program without compiling it. With `--json` it writes the errors and warnings as
  JSON, for an editor. It is the first step to a language server, see `docs/lsp.md`
* The compiler no longer exits in the middle of a file on a syntax error
* `saad index main.sd` writes where every name is declared and used, with types and doc comments, as JSON for an
  editor. `--overlay path=file` reads the unsaved text of an editor. See `docs/lsp.md`

## Update v0.8.0 - 1. Nov 2026

* Global variables

```odin
count := 0;
names: [..]string;
origin: Point;           // with the default values of Point

@private
cache: [64]int;          // only for this namespace

bump :: () { count += 1; }
```

A global variable starts with a value that is known when compiling (literals, enum values and constants), or with
the default value of its type. Any function can use it, also one above it.

* The random library is named like Python's

```odin
import random;

dice := random.between(1, 6);   // both included
name := random.choice(names);
random.shuffle(cards);
picks := random.sample(names, 2);

rng := random.newRandom(42);    // repeatable, with the same methods
rng.between(1, 6);
```

* Generic methods of a struct that isn't generic, e.g `choice :: method <T>(r: *Random, xs: []T) -> T` called as `rng.choice(xs)`
* BREAKING: `rng.nextInt(min, max)` is `rng.between(min, max - 1)`, `nextFloat` is `random`, `next` is `bits`,
  `nextBool()` is `chance(0.5)`, and `random.shuffle(&rng, xs)` is `rng.shuffle(xs)` or `random.shuffle(xs)`

## Update v0.7.1 - 1. Nov 2026

* The standard library and breakout use switch where it reads better, e.g the kinds of types in `fmt` and
  `std/json`, the escapes and characters of the JSON parser, and the pickups of breakout
* A function doesn't need a return at its end when every way through it returns: an `if` with an `else`, or a
  switch with an `else` or one that handles every value of an enum or union, where every branch returns
* A case of a switch expression can give an untyped number to a switch of any number type, e.g `=> Minus;` for a u8

## Update v0.7.0 - 31. Oct 2026

* switch

```odin
switch status {
    case .open   { ... }
    case .closed
    case .locked { ... }
}

switch score {
    case 90...100 { ... }
    case 0        { ... }
    else          { ... }
}

choice := switch x {
    case 1 => "icecream";
    case 2 => "coffee";
    else   => "mango";
};
```

A switch on an enum or union without an `else` must handle every value. There is no fallthrough. A switch
always has a value to switch on, as `if` and `else` are for conditions.

* Tagged unions

```odin
Shape :: union {
    circle: Circle;
    rect:   struct { w, h: f32; };
    empty;
}

area :: (s: Shape) -> f32 {
    switch v in s {
        case .circle { return Pi * v.radius * v.radius; }   // v is the Circle
        case .rect   { return v.w * v.h; }
        case .empty  { return 0; }
    }
    return 0;
}

Option :: union <T> { none; some: T; }
```

`shape.kind` is which variant a union holds, as an enum: `if shape.kind == .circle { ... }`.
See `docs/switch_and_unions.md`. Unions are printed by `fmt` and read and written by `std/json`.

## Update v0.6.1 - 31. Oct 2026

* Options for `json.encode` and `json.decode`: indentation, the style of member names and enum values
  (camelCase, snake_case, kebab-case, ...), enums as numbers, omitEmpty for every member and strict decoding

```odin
json.encode(person, json.Pretty);
json.decode(text, &person, json.SnakeCase);
json.encode(person, json.Options{indent: 4, names: .snakeCase, omitEmpty: true});
```

* The default value of a struct member can use an enum that is declared after the struct, or in another file
* BREAKING: `json.encode(value, indent: 2)` is `json.encode(value, json.Pretty)`, and `v.toJson(indent: 2)` is `v.toJson(json.Pretty)`

## Update v0.6.0 - 31. Oct 2026

* Custom attributes and a JSON library

A struct marked with `@attribute` is an attribute. Its values go on struct members and are read through
reflection. `std/json` uses one to name and skip members. See `docs/reflection.md` and `docs/standard_library.md`.

```odin
import json;

Person :: struct {
    @json.Field(name: "first_name")
    firstName: string;
    age:       int = 18;

    @json.Field(skip: true)
    cache: *void;
}

main :: () {
    text := json.encode(Person{firstName: "Ada", age: 36});   // {"first_name":"Ada","age":36}

    p: Person;
    err := json.decode(text, &p);       // "" when it worked

    value, parseErr := json.parse("{\"langs\": [\"en\", \"da\"]}");
    first := value.get("langs").at(0).asString();
}
```

* Reflection descriptors are constants made by the compiler, one per type. Enums have all their values,
  struct members have their offset and attributes, and types that refer to themselves work.
* `sort`, `isSorted`, `reverse`, `indexOf`, `contains` and `swap` are methods on every slice, array and list,
  from the prelude: `xs.sort()`. Any generic method on `[]T` is one, e.g `sum :: method <T>(xs: []T) -> T`.
* `fmt.sprint` returns the formatted text, and `string.free()` frees it.
* Style: functions are camelCase (`newRandom`), enum values start lowercase (`Status.open`, `TypeKind.int`)
  and constants are PascalCase (`MaxIntValue`). Keywords can be enum values. See `docs/style.md`.
* Strings can have escaped quotes: `"say \"hi\""`. `_` can be used more than once in a declaration.
* BREAKING: The `slices` namespace is gone, its functions are methods now. `random.NewRandom` is
  `random.newRandom`, `fmt.NewStringBuilder` is `fmt.newStringBuilder` and `mem.NewArena` is `mem.newArena`.
  The enum values of `runtime.sd` start lowercase, e.g `TypeKind.struct`. `StructMember.value` and
  `TypeEnum.valueName` are replaced by `member.valueIn(data)` and `type.nameOf(value)`.

## Update v0.5.2 - 31. Oct 2026

* BREAKING: The builtin `print` is removed. Use `fmt.print`, which was called `fmt.Print`. It adds a newline,
  unless `newline: false` is given.

```odin
use fmt;

main :: () {
    print("% + % = %", 1, 2, 3);
    print("no newline", newline: false);
}
```

* The compound assignment operators `%=`, `^=`, `|=`, `&=`, `<<=` and `>>=`
* `fmt.print` prints the smallest `i64` correctly
* The tests of the standard library are in `tests/std/` and the tests of the backend in `tests/backend/`

## Update v0.5.1 - 31. Oct 2026

* The standard library is sorted into folders, so the top of `std/` stays clean. See `docs/standard_library.md`.

```
std/
  prelude/   runtime, List/Map and the string methods. Always there, without an import
  c/         namespace c: the C bindings
  fmt/       namespace fmt
  os/        namespace os, and os.windows for the Windows API
  vendor/    raylib
  math.sd  mem.sd  random.sd  slices.sd  time.sd
```

* New namespaces: `os` (files, environment variables, running commands), `time` (clocks, stopwatches,
  sleep), `random` (a seeded generator) and `slices` (generic sort, reverse, indexOf, contains)

```odin
import os;
import random;
import slices;

main :: () {
    text, ok := os.readFile("names.txt");
    names := text.split("\n");
    slices.sort(names);

    rng := random.NewRandom(42);
    random.shuffle(&rng, names);
    dice := rng.nextInt(1, 7);
}
```

* BREAKING: `printf` and `sprintf` moved from `fmt` to `c`, and the namespace `windows` is now `os.windows`.
  `import "fmt";` of a namespace of the standard library now means `use fmt;` (still with a warning).

## Update v0.5.0 - 31. Oct 2026

* Namespaces

A file can declare its namespace at the top. Any number of files, in any folders, can be in the same
namespace. See `docs/namespaces.md`.

```odin
// physics/body.sd
namespace game.physics;

Body :: struct { mass: f64; }
```

```odin
use game.physics;           // every public declaration
import fmt;                 // fmt.Print("%", x)
import math as m;           // m.sqrt(2.0)
import math.sin;            // a single declaration
import math.cos as cosine;

main :: () {
    b := Body{mass: 2.0};
    fmt.Print("% %", m.sqrt(b.mass), sin(0.0) + cosine(0.0));
}
```

The standard library is split into the top-level namespaces `fmt`, `math`, `mem`, `c` (the C bindings),
`raylib` and `windows`. `List`, `Map` and `string` are still always available.

* Attributes: `@private` and `@deprecated`

```odin
@private
helper :: () -> int { ... }   // Only visible inside its namespace

@deprecated("use add")
push :: method * (value: T) { ... }
```

* BREAKING: `import "fmt";` is deprecated in favour of `use fmt;` or `import fmt;`, and `std/arrays.sd`
  (the deprecated `appendInt`) is removed. `#` is reserved for compile-time features, so the old `#import`
  and `#extern` directives are gone. Use `extern "C" { ... }` blocks for C functions.

## Update v0.4.3 - 30. Oct 2026

* BREAKING: Struct literals and named arguments use `:` instead of `=`

```odin
Person :: struct {
    name: string;
    age:  int;
}

p := Person{name: "ada", age: 18};

greet :: (name: string, times := 1) {}
greet("ada", times: 3);
```

It matches the `key: value` of map literals, and a struct declaration can be copied into a struct literal by
replacing the types with values. The old `name = value` is an error that points to the new syntax.

## Update v0.4.2 - 30. Oct 2026

* Default values for struct members

```odin
Person :: struct {
    name:  string = "anon";
    age:   int    = 30;
    tags   := 3;        // The type comes from the default value
    pos:   Vec2;        // Gets the defaults of Vec2
}

p: Person;                 // name = "anon", age = 30, tags = 3
q := Person{name: "ada"};  // age = 30, tags = 3
```

Defaults are used when a struct is declared without a value, and for the members a struct literal leaves
out. They also work for anonymous structs, where the defaults are a part of the type, and for generic
structs, where `value: T = 1` takes the type of each instance. A default can be a literal, a constant, an
enum value or a struct literal, but can't call a function yet.

## Update v0.4.1 - 30. Oct 2026

* Anonymous structs and enums

A struct or enum type can be written inline without a name. In an expression, a struct literal or an
enumerator right after it makes a value:

```odin
person := struct {
    name: string;
    age:  int;
} {"ada", 36};

status := enum { open, closed }.closed;

older :: (p: struct { name: string; age: int; }) -> int {
    return p.age + 1;
}
```

Two anonymous structs or enums with the same members are the same type, so `person` can be passed to
`older`. Their name is their members, e.g `struct { name: string; age: int; }`. Anonymous structs can't
have constants or methods; give the struct a name for those.

## Update v0.4.0 - 30. Oct 2026

* Collections in the standard library

Dynamic arrays and maps are now written in Saad, in `std/collections.sd`. See `docs/collections.md`.

```odin
names: [..]string = ["ada", "bob"];
names.add("cy");
names.insertAt(0, "zed");
names.removeAt(0);
print("% %\n", names.first(), names.last());

ages := ["alice": 31, "bob": 27];   // Map<string, int>
ages["carol"] = 40;
counts: Map<string, int> = [:];
counts["word"] += 1;
for name, age in ages { print("% is %\n", name, age); }
```

`[..]T` is another way to write `List<T>`. The syntax comes from a collection protocol that any struct
can use: `c[k]` calls `index` or `indexRef`, `for x in c` and passing `c` as a slice call `elements`, and
literals call `add` or `set`. Maps keep their entries in the order they were added. `for key, value in m`
works for any collection with a `set` method whose elements have `key` and `value` members.

* BREAKING: `append(xs, v)` is replaced by `xs.add(v)`
* Methods on primitive types and enums, e.g `doubled :: method (x: int) -> int`
* Structs can be compared with `==` and `!=`, member by member
* Arguments and return values can now widen, e.g pass an `i32` where an `i64` is wanted

## Update v0.3.1 - 29. Oct 2026

* BREAKING: The signed integer types are renamed from `s8`, `s16`, `s32`, `s64` to `i8`, `i16`, `i32`, `i64`

```odin
a: i32 = -5;
b := 100 as i64;
```

`int` is still an alias for `i32`.

* Type aliases

A constant declaration whose value is a type declares a type alias. It works for every kind of type,
including instances of generic structs:

```odin
Byte     :: u8;
IntPtr   :: *int;
Ints     :: []int;
IntList  :: List<int>;
Hue      :: Color;
Callback :: (x: int) -> int;

main :: () {
    b: Byte = 255;
    numbers := IntList{};
    numbers.push(1);    // Methods of List<int> work through the alias
    h: Hue = .Red;
}
```

An alias is the same type as the type it names, so an `IntList` can be passed where a `List<int>` is wanted,
and `typeof` gives the name of the aliased type. Aliases can be used before they are declared.

## Update v0.3.0 - 29. Oct 2026

* Generic functions

Functions can take type parameters, written in angle brackets after `::`. The types are inferred from the
arguments of each call, and each distinct set of types gets its own copy of the function.

```odin
max :: <T>(elements: ...T) -> T {
    best := elements[0];
    for e in elements {
        if e > best { best = e; }
    }
    return best;
}

main :: () {
    a := max(3, 9, 4);   // T = int
    b := max(1, 2.5);    // T = float, a float literal wins over an integer literal
    x: i64 = 1;
    c := max(x, 10);     // T = i64, literals take the type of a typed argument
}
```

Typed arguments must agree: `max(a, b)` with an `i32` and an `i64` is an error, nothing is widened.
Every type parameter has to be used by a parameter, as there is no syntax to give the types explicitly yet.

* Methods on generic structs

Methods declared outside a struct declare the type parameters of the receiver:

```odin
set :: method <K, V>(m: *Map<K, V>, key: K, value: V) {
    append(m.keys, key);
    append(m.values, value);
}
```

The receiver must use each type parameter exactly once, e.g `Map<K, V>`. `Map<string, V>` is an error, as methods
cannot be specialized for some types.

* Methods declared inside structs

Methods can be declared inside a struct, where they get an implicit `self`. `method` gives a read-only `self`,
and `method *` a `self` that can be changed:

```odin
Map :: struct <K, V> {
    keys:   [..]K;
    values: [..]V;

    get :: method (key: K) -> V {
        for i in 0..self.keys.count {
            if self.keys[i] == key { return self.values[i]; }
        }
        empty: V;
        return empty;
    }

    set :: method * (key: K, value: V) {
        append(self.keys, key);
        append(self.values, value);
    }
}
```

Members are only reached through `self`, e.g `self.keys`. Methods don't change the size or members of the struct.

In a `method`, nothing in `self` can be changed: assigning to `self.count`, taking `&self.pos`, calling a
`method *` on `self` and `for *` over a fixed size array member are errors. Copy it into a local first if you
want to change a copy (`copy := self.pos`). Read-only is shallow: what the members point to can still be changed,
e.g the elements of a dynamic array member.

* Methods can now be called before they are declared, and on values that are not variables, e.g `make_map().set(k, v)`
  (the value is put in a temporary, so the change is lost)

Bug fixes:

* Fixed untyped literals passed as varargs not taking the type of the variadic parameter e.g `f(a, 100)` with `f :: (xs: ...i64)`
* Fixed a struct declared after a variable of its type not having its members resolved

## Update v0.2.9 - 29. Oct 2026

* Generic structs

Structs can now take type parameters, written in angle brackets after `struct`

```odin
List :: struct <T> {
    elements: [..]T;
    count: int;
}

Pair :: struct <A, B> {
    first:  A;
    second: B;
}

main :: () {
    numbers: List<int>;
    append(numbers.elements, 1);

    pair  := Pair<int, float>{1, 2.5};
    pairs := Pair<List<int>, *Pair<int, int>>{};
}
```

Every distinct set of type arguments creates its own struct (monomorphization), so `List<int>` and `List<float>` are two
separate types with their own sizes. Writing `List<int>` in two places refers to the same type.

Not supported yet: methods on generic structs (methods on a specific instance like `*List<int>` work), constants
inside generic structs, function types as members of generic structs and type aliases like `MyList :: List<int>`

Bug fixes:

* Fixed keywords directly followed by an operator e.g `int>` being lexed as identifiers

## Update v0.2.8 - 30. May 2026

Big changes to functions to make them first-class citizens

Function definitions can now appear as normal expressions to create annonymous functions.

For example:
```odin
MyButton :: struct {
    onClick: () -> void;
}

main :: () {
    // Here we assign a function to the onClick handler
    btn := MyButton{
        onClick: () {
            Print("You clicked!");
        }
    };

    btn.onClick(); // Prints You clicked!

    // Here we define a fixed array of functions
    myFuncs := [
        () { Print("0"); },
        () { Print("1"); },
        () { Print("2"); },
    ];

    for func in myFuncs {
        func(); // 0, 1, 2
    }
}
```

Bug fixes:

* Fixed assignment to pointer that would dereference the pointer on assigment making normal pointer assignment impossible
* Fixed Print not producing newlines correctly because of default arguments being wrong

## Update v0.2.7 - XX. Mar 2026

* Fixed break and continue in for-loops or while-loops not correctly being attached to the correct loop
* Fixed name collision when having two constants with the same name in different scopes
* Fixed crash due to .data array member not being resolved
* Fixed wrong precedence with casting using 'as'
* Fixed constant identifiers not transforming to float
* Fixed `append` being broken when appending structs in a variable

## Update v0.2.6 - 26. Mar 2026

* Constants within structs can now refer to other constants within the same struct

```odin
Color :: struct {
    r, g, b, a: u8;

    Red   :: Color{255, 0, 0, 255};
    Green :: Color{0, 255, 0, 255};
    Blue  :: Color{0, 0, 255, 255};

    Rainbow :: [Red, Green, Blue];
}
```

## Update v0.2.5 - 25. Mar 2026

* Structs can not have constant members that live on the struct instance

```odin
Color :: struct {
    r, g, b, a: u8;

    Red   :: Color{255, 0, 0, 255};
    Green :: Color{0, 255, 0, 255};
    Blue  :: Color{0, 0, 255, 255};
}

main :: () {
    Print("%", Color.Red);
    Print("%", Color.Green);
    Print("%", Color.Blue);
}
```

* Structs can now be defined and used in any order

Before, structs had to be declared before any using structs like in C.
Now there is no order to how structs can be defined

* Bug fixes

** Fixed structs being allowed to have recursive definitions

```odin
Foo :: struct {
    x: Foo; // <-- This is not allowed
}
```

** Fixed and correctly detect cycles in struct sizing
```odin
A :: struct {
    b: B;
}

B :: struct {
    a: A; // <-- This is not allowed, since it would do a cycle back to typechecking A
}

```

## Update v0.2.4 - 16. Mar 2026

* BREAKING: New syntax for casting

The keyword 'cast' is now replaced with the suffix 'as' keyword, like in Rust

```odin
myString := "New cast syntax" as *u8;

memory := malloc(1024) as *u8;

mySmallNumbers := [1 as u8, 2, 3, 4, 5];
```

Auto-casting with 'xx' is left unchanged.

The 'as' way of casting is often more natural to write as you append to the right of your expression when you need a cast,
opposed to cast(type) being prefix and requiring paranthesis.

## Update v0.2.3 - 13. Mar 2026

* Structs can now appear as constants

```odin
MyColor :: Color{255, 127, 0, 255};
```

### Minor fixes

* Fixed wrong casting behavior for integers. Now works correctly with the new fmt.Print
* Fixed wrong struct sizing leading to weird behavior

## Update v0.2.2 - 07. Mar 2026

### Better enums

Enums now have the members:

* ```count```: To get the number of enum values
* ```names```: To get the string representation of the enum values
* ```values```: To get an array of all the enum values of the enum

```odin
Fruit :: enum {
    mango,
    kiwi,
    watermelon,
    dragonfruit,
    pear,
    apple,
}

main :: () {

    print("%\n", Fruit.count);

    for name in Fruit.names {
        print("%\n", name);
    }

    for value in Fruit.values {
        print("%\n", cast(int) value);
    }

}
```

### Minor fixes
* Fix ```append``` not working with literals
* Fix lots of issues in runtime.sd after strings are now 16 bytes slices

## Update v0.2.1 - 18. Feb 2026

* Introduction of default parameters and positional arguments for functions

Function parameters can now have default values

```odin
Myprint :: (format: string, args: ...any, newline := true) {
    Print(format, ...args);
    if newline {
        Print("\n");
    }
}

main :: () {
    Myprint("Default parameters are %", "useful during refactoring or providing an extensible api", newline: false);
}


```

## Update v0.2 - 1. Feb 2026

* Introduction of runtime type reflection. 

Its now possible to inspect the type of variables at runtime using the new ```std/reflect.sd``` package

See ```tests/runtime_reflection.sd``` as an example of how to use it

* Introduced variadic function parameters

Its now possible to declare a function parameter as being variadic and passing variadic arguments to functions just like in  
any other language.

Example:
```odin
printArguments :: (args: ...any) {
    for arg, i in args {
        print("Arg % = %", i, arg);
    }
}

main :: () {
    printArguments("Hello! My name is Charles", 420);
}
```

* External C functions now has to be declared inside an extern block instead of being at the end of each function definition

Old syntax:
```odin
printf  :: (format: string, args: ...any) -> int #extern "C"
sprintf :: (buffer: *u8, format: string, args: ...any) -> int #extern "C"
```

New syntax:
```odin
extern "C" {
    printf  :: (format: string, args: ...any) -> int;
    sprintf :: (buffer: *u8, format: string, args: ...any) -> int;
}
```
