# Generics in the front-end

How generic structs, functions and methods are implemented. Everything happens in the parser and the
typer. By the time the program reaches `ir_lower.c`, every generic has been replaced by ordinary
structs and functions, so the IR, `regalloc.c` and `x64_emit.c` know nothing about generics.

## Generic structs (monomorphized by copying)

```odin
List :: struct <T> { elements: [..]T; count: int; }
numbers: List<int>;
```

* The parser stores the type parameters on `AstStruct.type_params`. `List<int>` in a type position becomes a
  `TYPE_GENERIC_INSTANCE` (a name plus type arguments). `scan_type_arguments()` looks ahead to tell `List<int>`
  apart from a less-than comparison.
* The generic struct itself is never checked or sized (`check_struct_defn` returns early).
* `resolve_type()` on a `TYPE_GENERIC_INSTANCE` calls `instantiate_generic_struct()`. The struct is copied
  with its member types deep copied by `copy_type()`, because `resolve_type()` resolves types in place. The copy
  sits below a scope that binds each type parameter to its type argument. It is then sized by the normal
  `check_struct_defn()`.
* Instances are cached on the generic struct by name, e.g `List<int>`. Structs are compared by name, so that
  name is the identity of the type.

## Generic functions (monomorphized by parsing again)

```odin
max :: <T>(elements: ...T) -> T {...}
max(3, 9, 4);   // instance max<int>
```

* The parser stores the type parameters on `AstFunctionDefn.type_params`, and remembers
  `first_token_index`, the first token of the function.
* The generic function is not checked (`check_generic_function_defn()` only checks what is known without
  type arguments).
* At a call, `instantiate_generic_function_call()` infers the type arguments: `unify_types()` matches each
  parameter type as written (e.g `*Map<K, V>`) against the type of the argument (e.g `*Map<int, string>`)
  through pointers, arrays, variadics, function types (`f: (T) -> U` given a `(x: int) -> string`) and generic
  struct instances.
  * Typed arguments must agree exactly (aliases like `int` and `i32` are the same type). Nothing is widened.
  * Untyped literals give way to typed arguments. Between untyped literals a float wins over an integer.
    Only untyped literals give the same type as `x := 1` and `x := 2.5`, which is `int` and `float`.
* `instantiate_generic_function()` makes an instance by **parsing the function again** from its tokens
  (`reparse_generic_function()`), below a scope that binds the type parameters. That gives each instance its
  own fresh AST without a deep copy of every kind of node. The instance is then checked like any other
  function, so all the state the typer puts on a function is per instance.
* Instances are cached on the generic function by name, e.g `max<int>`. They are added to the cache before
  they are checked, so recursion finds them. Nested instantiation stops at `GENERIC_DEPTH_LIMIT` (64).
* `call->func_defn` points to the instance, so the `lower_program()` worklist only lowers instances that
  are called. Their symbols are mangled from the type arguments, e.g `max$int`.
* A `>>` that closes two lists of type arguments is split without changing the token
  (`parser->split_shift_right_token`), as the tokens are parsed more than once.

## Type arguments at a call

```odin
x := max<f64>(1, 2.5);
p := pairOf<int, string>(7);                       // B is only in the return type, so it can only be given
users, err := conn.query<User>("SELECT * FROM users");
names := users.map<string>(nameOf);                // only U: the T of map comes from the receiver
```

* The parser reads `name<...>(` as a call with type arguments when the tokens between `<` and `>` can be a list of
  types (`scan_type_arguments()`) and a `(` follows, like C#. They are stored on `AstFunctionCall.type_args`.
  `a < b > (c)` is read as such a call too, so that comparison needs parentheses.
* In `instantiate_generic_function_call()` the given types are bound first. The arguments of parameters whose
  type parameters were all given are not used for inference, but checked against the instance like the arguments
  of any call, so `max<f64>(1, 2)` converts the literals.
* A call can give the first type parameters and leave the rest to inference.
* For a method call (`x.m<...>()`, also on slices), the type arguments are the method's own type parameters: those
  that the type of its receiver doesn't mention. The `T` of `List<T>` always comes from the list.
* A type parameter that no parameter uses is allowed. A call that doesn't give it is an error with a hint.

## Short lambdas

```odin
adults := users.filter(u => u.age >= 18);           // u is a User, from the T of filter
names  := users.map(u => u.name);                   // U = string, from the expression
total  := prices.reduce(0.0, (sum, p) => sum + p);  // Acc = f64 from the 0.0, so sum is an f64
double: (int) -> int = x => x * 2;                  // the types from the type of the variable
each(xs, x => print("%", x));                       // a lambda that gives nothing, for an (int) -> void
answer := () => 42;                                 // no parameters, so nothing needs to be known
```

* `x => expr`, `(a, b) => expr` and `() => expr` are lambdas of one expression. The parser
  (`parse_short_lambda()`) makes an `AstFunctionDefn` with `is_short_lambda`, parameters without types, and a body
  that returns the expression. Before `=>` there must be one name, or names in parentheses, so `(a + b) => ...` is
  not a lambda. In the header of a statement it is only a lambda inside the arguments of a call, so the `=>` of a
  `case` is not taken for one.
* The types come from where it is used. `check_lambda_expression()` takes them from the wanted function type, e.g
  of a variable or a parameter. Without one, a lambda with parameters is an error with a hint.
* The result type is the type of the expression when it isn't known (`infer_return_type`, set in `check_return()`).
  A result of `void` makes the body a statement, so `x => print(x)` works for an `(int) -> void`.
* At a call of a generic function, a short lambda is checked after the other arguments
  (`check_short_lambda_argument()`). Its parameter types are the types as written (e.g `(T) -> U`) with the type
  parameters that the other arguments bound put in (`bound_param_type()`), and the type of the checked lambda then
  binds the rest through `unify_types()`, e.g the `U` of `map`. A parameter type that isn't known is an error.
* Like other lambdas, it can use the variables of the functions around it, as copies (see `docs/closures.md`).
* A parameter of a type parameter, e.g `f: F` of `escape :: <F>(f: F) -> F`, takes its function type from the type
  wanted of the call's result, e.g the return type in `return escape(x => x + n);`, or from a lambda without
  parameters, e.g `escape(() => i)`.

## Methods

```odin
// Declared outside the struct
set :: method <K, V>(m: *Map<K, V>, key: K, value: V) {...}

// Declared inside the struct
Map :: struct <K, V> {
    get :: (key: K) -> V {...}            // read-only self
    put :: * (key: K, value: V) {...}     // mutable self
}
```

* A generic method is added to the methods of the generic struct (`register_generic_method()`). Its receiver
  must be the generic struct with exactly the method's type parameters as type arguments, each used once, so
  there is no partial specialization. Looking up a method on an instance falls back to its generic struct.
  Each instance of the method is added to the methods of the instance of the struct it is called on.
* `register_methods_early()` adds the methods of a file to their structs before anything is checked, so
  methods can be called before they are declared.
* A generic method of a struct that isn't generic, e.g `choice :: method <T>(r: *Random, xs: []T) -> T`, is added to
  the methods of the struct (`TypeStruct.method_struct` on the generic). Its type parameters are inferred at the
  call like for a generic function, and its instances are plain functions named after the struct, e.g
  `Random.choice$int`.
* A generic method of a generic struct can have type parameters of its own, besides those of the receiver, e.g
  `convert :: method <U> (f: (T) -> U) -> Box<U>` inside `Box :: struct <T>`, or outside it
  `convert :: method <T, U>(b: Box<T>, f: (T) -> U) -> Box<U>`. Such a method also gets `method_struct`, so its
  instances are plain functions, e.g `Box.convert$int$string`: one instance of `Box<int>` can have many instances
  of `convert`, which would clash as methods of the instance. Inside a struct, the method's own type parameters
  can't have the names of the struct's.
* A method on slices can have type parameters of its own too, e.g `map :: method <T, U>(xs: []T, f: (T) -> U) -> [..]U`.
* A generic method whose receiver is `[]T` (e.g `sort :: method <T>(xs: []T)`) is a method on slices
  (`register_slice_method()`). It goes in `Typer.slice_methods` instead of on a struct. `xs.sort()` on a slice,
  fixed array or collection (a struct with `elements()`) is rewritten to the generic call `sort(xs)`
  (`rewrite_slice_method_call()`), unless the type has a member or method of that name. Its instances are plain
  functions. When a parameter `value: T` gets a fixed array, `T` is bound to the slice type, as fixed arrays are
  passed as slices.
* A method declared inside a struct is desugared by the parser (`add_implicit_self()`) into the outside form:
  it gets the struct's type parameters and an implicit first parameter `self: *Map<K, V>`. Its body is parsed
  in the scope around the struct, so members are only reached through `self`. The struct keeps these methods
  in `AstStruct.inside_methods`, not as members, so they don't change its layout.
* `self` is always a pointer. In a `method` (not `method *`) the typer rejects anything that could change
  `self`: assigning to it or to a place inside it, taking an address inside it, calling a method that can change
  its receiver on it, `append` to one of its members, `for *` over a fixed size array member, and storing,
  passing or returning the `self` pointer. See `readonly_self_place()`.
  Read-only is shallow: what members point to, like the elements of a dynamic array, can still be changed.
* At a call `x.name(...)` the receiver is adjusted to what the method wants (`rewrite_as_method_call()`): `&x`
  for a pointer receiver, `*x` for a value receiver called through a pointer. A non-addressable receiver like
  `make_map().set(k, v)` is put in a temporary whose address is passed, so changes to it are lost.

## Constants in generic structs

```odin
Stack :: struct <T> {
    ...
    make  :: (capacity := 2) -> Stack<T> {...}   // has the T of the struct, so no <T> of its own
    Empty :: Stack<T>{};
}
xs := Stack<int>.make(64);
IntStack :: Stack<int>;
ys := IntStack.make(8);
```

* A constant inside a generic struct (a value or a function) is a constant of each instance. The parser records the
  first token of every declaration (`AstDeclaration.first_token_index`), and `instantiate_generic_struct()` parses the
  constants again for the instance with `reparse_struct_constant()`, below the scope that binds the type parameters. So
  each instance has its own copies in its `static_members`, like default values of members.
* They are checked where they are first used (`check_instance_constant()`), not with the instance, so a constant that
  only works for some type arguments, e.g `Limit :: 10 as T`, is only an error where it is used with the others. A
  constant used by another constant, e.g `Two :: [Empty, Empty]`, is checked first.
* `Stack<int>.make` in an expression: `parse_leaf()` reads `Name<...>` followed by a `.` as an identifier that names an
  alias of the instance, which the compiler declares there (`parse_generic_instance_name()`). Its static members are then
  found like those of `IntStack :: Stack<int>;`. `Stack.make` without type arguments is an error with a hint, as `make`
  uses `T`.
* A function that doesn't use the type parameters of the struct is the same for every instance, so it is a function of
  the generic struct itself, and is called without type arguments of the struct:

  ```odin
  List :: struct <T> {
      ...
      make :: <U>(capacity := 4) -> List<U> {...}   // only its own U
  }
  xs := List.make<int>(16);
  ```

  Whether it uses them is found in the text of its declaration (`declaration_uses_type_param()`), as the declaration
  of a generic struct isn't checked, and it is checked once in the scope of the generic struct
  (`check_generic_struct_function()`). One that uses `T` is still a function of each instance, and the error says so.
* A function declared inside a struct (`AstFunctionDefn.static_struct`) is named after the struct, e.g `Vec.make`, or
  `List$int.make` for an instance, so the instances don't clash. It can have type parameters of its own, e.g
  `convert :: <U>(value: U) -> Box<T>`, but not one with the name of a type parameter of the struct.

## Constraints

A type parameter can be constrained to an interface, e.g `totalArea :: <S: Shape>(shapes: []S) -> f64`: a pointer to
the type must be a `Shape`, which is checked at the call, with a hint of the missing method. The calls in the
instance are direct. See `docs/interfaces.md`.

## Not supported yet

Generic functions as values, constraints of generic structs, function type members in generic structs,
and generic type aliases like `Pair2<T> :: Pair<T, T>`.

## Type aliases

`IntList :: List<int>;` is a type alias (`DECLARATION_TYPE_ALIAS`, `IDENTIFIER_IS_TYPE_ALIAS`). The parser
recognises a right-hand side that can only be a type (`starts_type_alias()`). A single name like
`Alias :: Point;` could also be a constant, so `check_declaration()` turns it into an alias when the name is a
type. An alias resolves to exactly the type it names. The type parameters bound in an instance of a generic
are aliases too, which is how `T` resolves inside an instance.
