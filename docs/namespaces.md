# Namespaces, imports and attributes

## Namespaces

A file says which namespace it is in with `namespace` as its first statement:

```odin
// mygame/physics/body.sd
namespace game.physics;

Body :: struct { mass: f64; }
```

* Any number of files, in any folders, can be in the same namespace. They see each other's declarations,
  also the private ones, without importing anything.
* Namespaces can use each other, also in a cycle.
* Files without a `namespace` are standalone, like the main file of a program.
* The standard library namespaces are top-level: `fmt`, `math`, `mem`, `os`, `time`, `random`, `c`,
  `dbms` and `raylib`, plus `os.windows`, `dbms.postgres`, `encodings.json` and `encodings.toml`. A project cannot add
  files to them. See `docs/standard_library.md`.
* The prelude (`List`, `Map`, the methods of strings and slices, and the runtime) is always there, without an import.

Before parsing, the compiler scans the folder of the main file (and every folder below it, except hidden
folders and `build`) and `std/` for files that start with `namespace`. Only the namespaces a program
imports or names are parsed.

`--project <folder>` scans that folder instead of the folder of the main file, e.g for a tool in `scripts/` that
imports the namespaces of the program beside it: `saad build scripts/tool.sd --project .`.

## Imports

```odin
import fmt;                 // fmt.print("%", x)
import math as m;           // m.sin(x), m.Vec2
import math.sin;            // a single declaration: sin(x)
import math.cos as cosine;  // a single declaration with another name
use os;                     // every public declaration of os
std_name := math.sqrt(2.0); // a fully qualified name works without an import
```

* `import a.b;` makes the last part of the name, `b`, usable as a qualified name. `as` renames it.
* `import a.b.c;` is a single declaration `c` of the namespace `a.b`, when there is no namespace `a.b.c`.
* `use a.b;` brings every public declaration of the namespace into the file.
* A file's own declarations win over imported names, explicit imports win over `use`, and `use` wins over
  the prelude.
* When two `use`s bring in the same name, using it is an error that lists where it is declared and how to
  write it with its namespace. It is not an error as long as the name isn't used.
* A file sees its own declarations, those of the other files of its namespace, what it imports and uses, and the
  prelude. Nothing else, whatever order the files are compiled in.
* Methods are seen by other rules, see below: `xs.add(1)` needs no import.
* `import "fmt";` (a string) is the old way to import a file. It still works, with a warning for files in
  a namespace. For a namespace of the standard library it means `use fmt;`.

Structs and enums are told apart by their namespace: `game.render.Vec2` and `geometry.Vec2` are different
types, also inside generic instances and anonymous structs. Their names in error messages and `typeof`
include the namespace. Functions of a namespace get it as a prefix of their symbol, e.g.
`game$physics$collide`.

## Methods

Where a method can be called depends only on where it is declared:

* **Declared with its type**, in the same namespace (or the same file, for a file without a namespace), a method belongs
  to the type. It can be called wherever the type is, without an import, like the methods of `List` and `string`.
* **Declared in another namespace** than its type's, a method is an extension of the type. It is seen in the files of
  that namespace, and in the files that import or use it:

```odin
namespace game;
use raylib;

xz :: method (v: Vector3) -> Vector2 { return {v.x, v.z}; }   // An extension of raylib.Vector3
```

  Every file of `game` can call `position.xz()`, and so can a file with `import game;` or `use game;`. Elsewhere it is
  an error that says to import `game`.
* A `@private` method is seen only in its namespace.
* The order of the files doesn't matter: every method is put on its type before anything is checked, so a method can
  be used above where it is declared, and in any file of its namespace.
* A type has one method of a name. Two namespaces that give a type a method of the same name is an error.

## Attributes

An attribute describes the declaration that follows it. It is written with `@`, as `#` is reserved for
compile-time features.

```odin
@private
grow :: method * () { ... }

@deprecated("use add")
push :: method * (value: T) { ... }

@private @deprecated
Slot :: struct { index: int; }
```

* Attributes go before a function, method (also inside a struct), struct, enum, constant, type alias or global
  variable, at the top of a file. Not inside functions. A struct member takes `@embed` and the values of attribute
  structs, and so do functions and methods (see `docs/reflection.md`).
* Unknown, repeated and misplaced attributes are errors.
* Structs marked with `@attribute` are attributes of your own, which go on struct members and are read through
  reflection, e.g `@json.Field(name: "id")`. See `docs/reflection.md`.

| Attribute | |
| --- | --- |
| `@private` | Only visible inside its namespace, in any of its files. In a file without a namespace, only inside the file. `use` and imports leave it out. A public function cannot take or return a private type |
| `@deprecated("message")` | Using it gives a warning with the message. The message is optional |
| `@attribute` | On a struct: its values can be given to struct members as attributes |
| `@embed` | On a struct member: its members and methods can be used on the struct it is in. See `docs/embedding.md` |
| `@threadLocal` | On a global variable: each thread has its own, which starts with the start value of the global. See below |

### @threadLocal

```odin
@threadLocal requests := 0;     // Counted by each thread for itself
```

The `@threadLocal` globals of a program are laid out in one block, and each thread gets a copy of their start values
the first time it runs a function that uses one (`newThreadBlock()` in `std/prelude/thread_blocks.sd`). A function that uses
one looks up the block of its thread once, when it starts: `FlsGetValue` on Windows and `pthread_getspecific` on
Linux. The block is freed when the thread ends. `thrownError` of the prelude is one, so threads throw and catch at the
same time without seeing each other's errors.

## Not done yet

* A project file that lists or excludes folders, for big projects.
* `use` with a list of names, e.g. `use math.{sin, cos}`. Import each name on its own line for now.
* The attributes of the language on struct members, and attribute values on other declarations than members.
