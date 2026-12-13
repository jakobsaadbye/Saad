# Closures

**Status:** closures are built, with the captures in the frame (way A below), and a `Code` lambda is a closure (steps 1
and 2 of "Order" at the end). The rest of the parts about dbms are a design.

A lambda can use the locals of the function around it. It gets a copy of each one it uses, made when the lambda is
made:

```odin
minAge := 18;
adults := users.filter(u => u.age >= minAge);

scale := 2.5;
scaled := points.map(p => Point{p.x * scale, p.y * scale});
```

Before closures a lambda could only use its parameters, constants and globals. Only the lambda of an expression tree
could use more, because the compiler put the values in the tree. Closures make that one rule for every lambda, so a
library like dbms needs nothing of its own from the compiler (see "Code and dbms").

## The rules

* A lambda, short (`x => expr`) or long (`(x: int) -> int { ... }`), can use the locals and parameters of the
  functions around it. Each one it uses is a **capture**.
* A capture is a **copy**, made when the lambda is made, i.e when the expression of the lambda runs. A change of the
  variable after that isn't seen by the lambda, and the lambda can't change the variable:

  ```odin
  n := 1;
  f := () => n;
  n = 2;
  print("%", f());   // 1

  g := () -> int { n += 1; return n; };   // error: 'n' is a copy in the lambda, it can't be assigned
  ```

  To share a variable, capture a pointer to it: `p := &n; g := () { *p += 1; };`.
* A copy is like an assignment: a struct is copied, a `[..]T` or a string copies its header and shares its memory,
  as `b := a` does.
* A lambda in a loop captures the values of that turn. To keep each one after the turn, `escape` it (see "Where the
  captures live"), as the block of captures of a lambda is made again in each turn:

  ```odin
  for i in 0..3 { callbacks.add(escape(() => i)); }   // 0, 1 and 2
  ```
* A lambda in a lambda can capture the captures and parameters of the lambdas around it, e.g
  `teams.filter(t => t.members.some(m => m.age >= minAge))`.
* In a method, `self` is a parameter like any other: capturing it copies the pointer.
* A lambda that captures nothing is a plain function, as today.
* A function declared with `::` is never a closure. It can't use the locals of a function around it, as today: only
  a lambda (an expression) captures.

## What a function value is

A value of a function type, e.g `(T) -> bool`, is one word, as before:

* A plain function, and a lambda without captures, is the address of the function.
* A lambda with captures is the address of its block of captures + 1. The block is:

  ```
  +----------+--------+-----------+-----------+
  | function | size   | capture 0 | capture 1 | ...
  +----------+--------+-----------+-----------+
  ```

* A function's address is even (the compiler aligns each function), so the lowest bit says which it is. A call through
  a function value checks it: an odd value calls the function of the block, with the block as a hidden last argument,
  and an even one calls the function as before. So a plain function can be given for any function type, and a struct
  with a member of a function type keeps its size.
* The block has its size, so `escape` can copy it without knowing what's in it.

### C

A C function takes a plain function pointer. A plain function or a lambda without captures can be given to one. A lambda
with captures is an error, as C can't pass them:

```odin
pthread_create(&id, null, worker, &job);         // fine: worker is a plain function
pthread_create(&id, null, a => run(a, job), null);   // error: the lambda captures 'job', which a C function can't take
```

The `argument: *void` of a C callback is how C passes state.

A function of C as a value, e.g of `GetProcAddress` or `dlsym`, has the type `extern (...) -> T`. A call through it is a
call of C, like one of an extern function: a function type of Saad would give it hidden parameters for its results and
take an odd address for a closure.

```odin
sslNew := GetProcAddress(ssl, "SSL_new") as extern (ctx: *void) -> *void;
handle := sslNew(ctx);
```

A function of Saad can't be given for one, as it is called differently.

## Where the captures live

Two ways were weighed, and A is built:

**A. In the frame of the function that makes the lambda.** The block is a hidden local, so making a closure allocates
nothing. It is valid until that function returns. That covers most uses: `map`, `filter`, `sortBy`, `find`, a
query, a callback used while the function runs.

* A lambda with captures that leaves its function is an error where the compiler sees it: `return` of it (or of a local
  that was given one), giving it to a global, or storing it through a pointer, e.g `button.onClick = () => n`.
* To keep a closure for longer, copy its captures to an allocator: `kept := escape(f)` (to `currentAllocator()`) or
  `escape(f, allocator)`, in `std/prelude/allocator.sd`. Then the closure is valid as long as that memory is.
* A function that keeps a function value it was given, e.g `onClick(handler)`, has to `escape` it. It can't know
  whether the value has captures, so `escape` of one without captures returns it as it is.

**B. Always in `currentAllocator()`.** It's simpler to use, as every closure can be kept. But every `filter(u => u.age
>= minAge)` allocates, the memory has no owner, and `--check-memory` reports each one as a leak unless an arena is used.

**A is built.** It costs nothing in the usual case, and fits a language without a GC. What A can't catch is a function
that keeps a parameter of a function type without `escape`, e.g by storing it in a member of its struct. This is the
same as keeping a pointer to a local, which Saad doesn't catch either. `--check-memory` could catch it later by
poisoning a frame's captures when the function returns.

## Code and dbms

A lambda given for a `Code<F>` parameter is a closure like any other, which also has its tree:

* `run := insertcode c; run(user)` runs it, so the same lambda can run on a `List` in memory or become SQL.
* The lambda is an `ast.Function` with `isLambda` set (a function defined with `::` is one without it), so a `switch`
  on `kind` handles every function in one case.
* A part of the lambda that doesn't use its parameters, e.g `minAge` or `time.now().addDays(-7)`, is an `ast.Value`
  with `value: () -> any`, a small closure that computes it, capturing what it uses. It runs only when the library
  calls it, like the lambda would. So nothing is computed when the tree is made.
* The tree's structure is the same for every call, so it is known while compiling (step 3, done for the parts outside
  a lambda: docs/compile_time.md); only the closures of its values change.

The design had a capture as an `ast.Identifier` with its index, and the values of the captures in `ast.Function`.
`value()` made that unneeded: a capture on its own, e.g `minAge`, is a part without the parameters too, so a library
gets the value of every such part the same way.

### How dbms makes SQL of it

Only the parts that use the row become SQL. A part that doesn't is a parameter `?`, whose value Saad computes when the
query runs:

```odin
db.posts.where(p => p.createdAt > time.now().addDays(-7));

// p.createdAt              uses p        -> the column created_at
// time.now().addDays(-7)   doesn't use p -> a parameter ?
// While compiling:  SELECT ... FROM posts WHERE created_at > ?
// At run time:      ? = node.value(), a time.Time
```

dbms checks the tree while compiling, in an `eval`, and an error points at the part of the lambda:

* A part that uses the row must be SQL: a column (`p.title`, `p.author.name` through a relation), an operator
  (`== != < > <= >= && || ! + - * /`), or a function dbms knows (`startsWith` is `LIKE 'x%'`, `contains`, `len`,
  `??` is `COALESCE`).

  ```odin
  db.posts.where(p => slugify(p.title) == "x");   // error: slugify isn't SQL, and it uses the row
  ```
* A part that doesn't use the row must be of a type a parameter holds: a number, string, bool, enum, `time.Time`, an
  optional of one, or a list of one for `IN`.

  ```odin
  db.posts.where(p => p.author == currentUser);   // error: a User can't be a parameter, compare p.authorId == currentUser.id
  db.posts.where(p => ids.contains(p.id));        // p.id IN (?, ?, ?)
  ```

```odin
where :: (c: Code<(T) -> bool>) -> Query<T> {
    sql :: eval toSql(c as *ast.Function);   // checks every node, makes "created_at > ?"
    ...
}
```

### compiler.error

`compiler.error(node, message)` in an `eval` reports a compile error at the code of the node, e.g where the lambda was
written, and the build fails. `compiler.warning(node, message)` is the same for a warning. This is how a library checks
the code it is given, like the compiler checks its own.

## What gets simpler

* Lambdas: one rule instead of "lambdas can't capture, except in an `Expr`".
* `std/prelude/expression_trees.sd` (`Expr<F>`, `ExprNode`) and `check_expression_tree` of `src/typer.c` are deleted:
  dbms is on `Code<F>`.
* A lambda in a lambda of a query can use the locals around it, which before was an error.

## How it is built

* **Typer** (`src/typer.c`): an identifier in a lambda that is a local of a function around it becomes a capture of the
  lambda, and of each lambda between them (`captures` of the lambda). Assigning to a capture is an error, and so are
  the escapes of way A and a lambda with captures for a C function.
* **IR** (`src/ir_lower.c`, see `closure_value`): making a lambda with captures fills its block, a slot of the frame.
  The lambda reads its captures from its hidden last parameter. A call through a function value checks the lowest bit.
  Nothing of it is new to the IR, so the backends and the interpreter (closures work in `eval`) are as they were, but
  for the alignment of functions in `src/x64_asm.c`.
* **Code** (`code_lambda_of` and `make_thunk` in `src/typer.c`): the tree of a `Code` lambda is made from a re-parse of
  it in the caller's scope, and each part without the parameters is the lambda
  `() => part`, given to `astTreeLazy` of `std/prelude/ast.sd`.
* **Tests:** `tests/closures.sd`, `tests/should_fail/closure_*.sd`, and the lambdas of `tests/code_parameters.sd`.
* **Later:** the hover of a lambda lists its captures.

## Order

1. **Done** Closures as above.
2. **Done** A `Code` lambda is a closure, and the `value()` of the parts that don't use the parameters replaces the
   values that were computed when the tree was made.
3. **Done** The tree of a `Code` is known while compiling, with `insertcode` of a part, and an `if` with a known
   condition leaving out the other branch.
4. **Done** dbms on `Code<F>`, making its SQL of the tree when the query runs, and the expression trees are deleted.
   Making the SQL while compiling was left out, to keep compile times small.
5. `compiler.error` and `compiler.warning` in an `eval`.

## Open

* The name `escape`. Other names: `keep`, `copyClosure`. And a way to free what it copied.
* A function that keeps a function value it was given, e.g in a member of its struct, without `escape`, isn't caught.
* Capture by reference, e.g a `&n` in the lambda that captures the pointer. Copies are enough for now: a pointer can be
  captured by hand.
* Whether a `::` function in a function, which today can't use the locals around it, should be able to.
