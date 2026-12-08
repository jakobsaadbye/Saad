# Closures

**Status:** a design, nothing of it is built yet. It comes before the new dbms (see "Order" at the end).

A lambda can use the locals of the function around it. It gets a copy of each one it uses, made when the lambda is
made:

```odin
minAge := 18;
adults := users.filter(u => u.age >= minAge);

scale := 2.5;
scaled := points.map(p => Point{p.x * scale, p.y * scale});
```

Today a lambda can only use its parameters, constants and globals, and `minAge` above is an error ("A lambda can't use
the variables of the function around it"). Only the lambda of an expression tree can, and only because the compiler
puts the values in the tree. Closures make that one rule for every lambda, so a library like dbms needs nothing of
its own from the compiler (see "Code and dbms").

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

  To share a variable, capture a pointer to it: `p := &n; g := () { p.* += 1; };`.
* A copy is like an assignment: a struct is copied, a `[..]T` or a string copies its header and shares its memory,
  as `b := a` does.
* A lambda in a loop captures the values of that turn:

  ```odin
  for i in 0..3 { callbacks.add(() => i); }   // 0, 1 and 2, not 3, 3 and 3
  ```
* A lambda in a lambda can capture the captures and parameters of the lambdas around it, e.g
  `teams.filter(t => t.members.some(m => m.age >= minAge))`.
* In a method, `self` is a parameter like any other: capturing it copies the pointer.
* A lambda that captures nothing is a plain function, as today.
* A function declared with `::` is never a closure. It can't use the locals of a function around it, as today: only
  a lambda (an expression) captures.

## What a function value is

A value of a function type, e.g `(T) -> bool`, is two words: the function, and a pointer to its captures:

```
Function value          Captures (a block made when the lambda is made)
+----------+--------+   +------+---------+-----------+
| function | ------------>| size | minAge  | scale ... |
+----------+--------+   +------+---------+-----------+
```

* For a plain function, and a lambda without captures, the captures pointer is `null`.
* A closure's function takes the captures as a hidden first parameter. A call of a function value calls
  `function(captures, args...)` when `captures` isn't null, and `function(args...)` when it is. So a plain function
  can be given for any function type, and needs no change.
* The block starts with its size, so it can be copied without knowing what's in it (see "Where the captures live").
* `sizeof((int) -> int)` is 16. A struct with a member of a function type grows by 8 bytes for each one.

### C

A function type in an `extern` block, and in a struct of one, is a C function pointer: one word, no captures, as
today. A plain function or a lambda without captures can be given there. A lambda with captures is an error, as C
can't pass them:

```odin
pthread_create(&id, null, worker, &job);         // fine: worker is a plain function
pthread_create(&id, null, a => run(a, job), null);   // error: the lambda captures 'job', which a C function can't take
```

The `argument: *void` of a C callback is how C passes state.

## Where the captures live

This is the main decision. Two ways:

**A. In the frame of the function that makes the lambda.** The block is a hidden local, so making a closure allocates
nothing. It is valid until that function returns. That covers most uses: `map`, `filter`, `sortBy`, `find`, a
query, a callback used while the function runs.

* A lambda with captures that leaves its function is an error where the compiler sees it: `return` of it, assigning it
  to a global, to a member through a pointer, or adding it to a collection that isn't local.
* To keep a closure for longer, copy its captures to an allocator: `kept := escape(f)` (to `currentAllocator()`) or
  `escape(f, allocator)`. Then the closure is valid as long as that memory is. `free(kept)` frees it.
* A function that keeps a function value it was given, e.g `onClick(handler)`, has to `escape` it. It can't know
  whether the value has captures, so `escape` of one without captures returns it as it is.

**B. Always in `currentAllocator()`.** It's simpler to use, as every closure can be kept. But every `filter(u => u.age
>= minAge)` allocates, the memory has no owner, and `--check-memory` reports each one as a leak unless an arena is used.

**I suggest A.** It costs nothing in the usual case, and fits a language without a GC. What A can't catch is a function
that keeps a parameter of a function type without `escape`, e.g by storing it in a member of its struct. This is the
same as keeping a pointer to a local, which Saad doesn't catch either. `--check-memory` could catch it later by
poisoning a frame's captures when the function returns.

## Code and dbms

A lambda given for a `Code<F>` parameter is a closure like any other, which also has its tree:

* `c(user)` calls it, so the same lambda can run on a `List` in memory or become SQL.
* The lambda is an `ast.Function` with `isLambda` set (a function defined with `::` is one without it), so a `switch`
  on `kind` handles every function in one case.
* In the tree, a capture is an `ast.Identifier` with `capture` set to its index (`-1` when it isn't a capture), like
  `parameter` for a parameter. `ast.Function` gets `captures: []any`, the values of the closure this call was given.
* A part of the lambda that doesn't use its parameters gets `value: () -> any`, a small closure that computes it with
  the same captures. It runs when the library calls it, like the lambda would, never on its own. `ast.Value` goes away.
* So the tree has no values, and is the same for every call: a constant while compiling.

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
* `std/prelude/expression_trees.sd` (`Expr<F>`, `ExprNode`) and the tree code of `src/typer.c` (`tree_of`,
  `check_expression_tree`, the re-parse of the lambda for its values, the flag `is_expression_tree`) are deleted once
  dbms is on `Code<F>`.
* The lambda of a `Code<F>` doesn't need the scope of the caller to make its values (`code_scope` and `code_function`
  of a `Code` parameter).
* A lambda in a lambda of a query can use the locals around it, which today is an error.

## How to build it

* **Typer:** an identifier in a lambda that is a local of a function around it becomes a capture of the lambda, and of
  each lambda between them. The list of captures is on the lambda, with their types. Assigning to a capture is an
  error. The checks of escaping (way A).
* **IR:** making a lambda with captures stores them in its block (a hidden local of the frame) and gives a function
  value of two words. The closure's function reads them from its hidden first parameter. A call of a function value
  checks the captures pointer.
* **Backends:** the interpreter (so closures work in `eval`), C and LLVM: function values of two words, and C function
  pointers for `extern`.
* **Reflection:** a function type has size 16, and `Type` says whether a value has captures.
* **LSP:** the hover of a lambda lists its captures.
* **Tests:** captures of each kind (number, struct, list, pointer, `self`), loops, nested lambdas, copies, the errors
  (assigning a capture, escaping, a capturing lambda for C), `escape`, closures in `eval` and in generic functions.

## Order

1. Closures as above.
2. A `Code` lambda is a closure: `Identifier.capture`, `Function.captures` and `value` of the parts that don't use
   the parameters replace `ast.Value`.
3. The tree of a `Code` is a constant while compiling, with `insertcode` of a part, and an `if` with a constant
   condition leaving out the other branch.
4. `compiler.error` and `compiler.warning` in an `eval`.
5. dbms on `Code<F>`, with its SQL made and checked while compiling. Then the expression trees are deleted.

## Open

* Way A or B for the captures (above).
* The name `escape`. Other names: `keep`, `copyClosure`.
* Capture by reference, e.g a `&n` in the lambda that captures the pointer. Copies are enough for now: a pointer can be
  captured by hand.
* Whether a `::` function in a function, which today can't use the locals around it, should be able to.
