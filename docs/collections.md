# Collections

`List<T>` and `Map<K, V>` live in the namespace `collections` of the prelude (`std/prelude/collections/`: `list.sd`,
`map.sd`, `optional.sd`, `hash.sd` and `interfaces.sd`) and are written in Saad. The compiler has no
special knowledge of them. They get their syntax from a small **collection protocol**: methods with
certain names that any struct can declare. A library author could have written them, and can write
other collections that feel just as built in.

Every file has them without an import, as if it had `use collections;`. A file's own declarations and its own uses
win over them, so a file can still declare its own `List` or `Map`. `collections.List<int>` names it with its namespace.
See `docs/arrays_slices_lists.md` for how a list differs from a fixed array and a slice. `[..]T` always means the standard `List<T>`.

## The collection protocol

| Syntax | Means | Method to declare |
| --- | --- | --- |
| `c[k]` (read) | `c.index(k)`, or `*c.indexRef(k)` if there is no `index` | `index :: method (key: K) -> V` |
| `c[k] = v`, `c[k] += v`, `&c[k]`, `c[k].x = v`, `c[k].mutatingMethod()` | `*c.indexRef(k)` | `indexRef :: method (key: K) -> *V` |
| `for x in c`, `for x, i in c`, `for *x in c` | loops over `c.elements()` | `elements :: method () -> []T` |
| `for key, value in c` | loops over `c.elements()`, taking the `key` and `value` members of each element | `elements` and `set`, with elements that have `key` and `value` members |
| `c` where a `[]T` is wanted, `print`, `any` | `c.elements()` | `elements` |
| `c.sort()`, `c.filter(f)`, ... (a method on slices, unless `c` has its own) | `sort(c.elements())`, also through a pointer and on `self` in the collection's methods | `elements` |
| `[a, b, c]` where a collection is wanted | `tmp.reserve(3); tmp.add(a); ...` | `add :: method * (value: T)`, `reserve` is optional |
| `[k1: v1, k2: v2]` | `tmp.reserve(2); tmp.set(k1, v1); ...` | `set :: method * (key: K, value: V)` |

Without a wanted type, `[k: v, ...]` is a standard `Map<K, V>` with the types of the first entry.
`[:]` is the empty map. It needs a wanted type, e.g. `m: Map<string, int> = [:];`.
`[a, b, c]` without a wanted type is still a fixed size array.

The typer rewrites these into ordinary method calls (`AstExpr.replacement`), so the backend only sees
calls. A collection literal is built in a hidden local (`AstArrayLiteral.collection_decl`).

```odin
// A complete collection: indexable, iterable, buildable from a literal and passable as a slice
Stack :: struct <T> {
    data:     *T;
    count:    i64;
    capacity: i64;

    add      :: method * (value: T) { ... }
    indexRef :: method (i: i64) -> *T { assert(i >= 0 && i < self.count); return &self.data[i]; }
    elements :: method () -> []T { ... }
}

s: Stack<int> = [1, 2, 3];
s[0] += 10;
for x in s { ... }
```

### As interfaces

The protocol is also a set of generic interfaces of the prelude: `Iterable<T>` (`elements`), `Growable<T>` (`add`),
`Indexable<K, V>` (`indexRef`) and `Keyed<K, V>` (`set`). A collection doesn't name them, it is each one whose methods
it has, so a function can take any collection, e.g `total :: (xs: Iterable<int>) -> int`, and `for x in xs` and
`xs[k]` work on the interface values too. See `docs/interfaces.md`.

## `List<T>` (`[..]T`)

```odin
xs: [..]int = [1, 2, 3];
ys := List.make<int>(64);   // empty, with room for 64 values
xs.add(4);
xs.insertAt(0, 0);
first := xs.removeAt(0);
last  := xs.removeLast();
for x in xs { ... }
total := sum(xs);   // sum :: (values: []int) -> int
```

| Method | |
| --- | --- |
| `add(value)` | Adds at the end |
| `insertAt(index, value)` | Inserts, moving the later values up |
| `removeAt(index) -> T` | Removes and returns, keeping the order |
| `swapRemoveAt(index) -> T` | Removes by moving the last value into the hole. O(1), changes the order |
| `removeWhere(f) -> i64` | Removes the values that `f` is true for, keeping the order, and gives how many. O(n) |
| `removeLast() -> T` | Removes and returns the last value |
| `first() -> T`, `last() -> T` | Assert that the list is not empty |
| `tryFirst() -> ?T`, `tryLast() -> ?T` | For lists that might be empty, e.g `xs.tryLast() ?? 0` |
| `isEmpty()`, `indexOf(value) -> i64` (-1 if missing), `contains(value)` | |
| `reverse()`, `copy() -> List<T>` | |
| `fill(value)` | Makes every value `value`, see `List.filled` below |
| `reserve(capacity)`, `clear()` (keeps the memory), `free()` | |

`List.make<T>(capacity := 4, allocator := currentAllocator()) -> List<T>` makes an empty list with room for `capacity`
values, which keeps the allocator. Adding that many doesn't
allocate again.

`List.filled(count, value, allocator := currentAllocator())` makes a list of `count` values that are all `value`, and
`xs.fill(value)` makes every value of a list `value`. A value that is a list, or has lists in it as its elements, is
copied with memory of its own for each element, so the rows of a grid don't share their memory:

```odin
grid := List.filled(n, List.filled(n, false));   // a [..][..]bool of n by n
grid[0][1] = true;                              // only changes row 0
cube := List.filled(2, List.filled(3, List.filled(4, 0)));
```

The value isn't used after, so a list given as the value can be freed afterwards. Other values are copied as they are,
e.g a struct with a pointer in it.

Members: `data: *T`, `count: i64`, `capacity: i64`, `allocator: Allocator`. The capacity starts at
4 and doubles.

## `Map<K, V>`

```odin
ages := ["alice": 31, "bob": 27];
ages["carol"] = 40;        // Adds or changes
a := ages["alice"];        // Asserts that the key is there
b := ages.get("dave", 0);  // With a fallback
c := ages.tryGet("dave") ?? 0; // An optional, ?int. See docs/optionals.md
counts[word] += 1;         // A missing key starts at the zero value
for name, age in ages { print("% is %", name, age); }
for *entry in ages { entry.value += 1; }   // To change the values
```

In `for key, value in m` the key and the value are copies. On a map the second name is the value, not the
index. A list keeps the index (`for x, i in xs`), as it has no `set` method.

| Method | |
| --- | --- |
| `set(key, value)` | Adds or changes |
| `get(key, fallback) -> V`, `tryGet(key) -> ?V`, `has(key)` | |
| `remove(key) -> bool` | Keeps the order of the other entries. O(n) |
| `keys() -> [..]K`, `values() -> [..]V` | In insertion order |
| `isEmpty()`, `reserve(count)`, `clear()`, `free()` | |

How it works: `entries` is a dense `[..]Entry<K, V>` in insertion order, and `slots` is an open
addressing table (linear probing, a power of two in size, at most 70% full) holding `entry index + 1`,
with 0 for an empty slot. Iteration is a loop over `entries`. Growing rebuilds only `slots`, with the
hashes cached in the entries. Removing shifts `entries` down and rebuilds `slots`.

## `Set<T>`

```odin
seen: Set<Vector2i>;
seen.add({1, 2});               // Nothing when it is there already
if seen.has(p) { ... }
if seen.tryAdd(p) { ... }       // True the first time
seen.remove(p);
primes: Set<int> = [2, 3, 5, 7];
for p in primes { ... }         // In the order they were added
present := points.toSet();      // Of a list, an array or a slice
```

| Method | |
| --- | --- |
| `add(value)`, `tryAdd(value) -> bool` | `tryAdd` is true when the value wasn't there |
| `has(value)` | |
| `remove(value) -> bool` | Keeps the order of the other values. O(n) |
| `isEmpty()`, `reserve(count)`, `clear()`, `free()`, `count` | |
| `elements() -> []T` | So `for x in s`, `print` and the slice methods work on it |

A set works like a map without values: `values` is a dense `[..]T` in insertion order, with a hash of each in
`hashes`, and `slots` is the same open addressing table as a map's. Its values need what the keys of a map need.

## Maps and sets of lists

Lists, arrays and slices have these methods, next to `map` and `filter`:

```odin
present := points.toSet();                 // Set<Vector2i>: each one once, in the order they first come
byId    := users.toMap(u => u.id);         // Map<i64, User>: each user by its id
byCity  := users.groupBy(u => u.city);     // Map<string, [..]User>: the users of each city, in order
```

* `toMap` keeps the last element of a key, when two have the same one. `groupBy` keeps all of them.
* The values of `toMap` are the elements. For other values, `toMap` the elements and read what you need from them, or
  build the map with a loop.
* Each takes an allocator last, like `map` and `filter`, null for the allocator of the thread.
* They are methods on slices in `collections/set.sd` and `collections/map.sd`, as `std/prelude/slices.sd` is below the
  collections and can't use them.

## Hashing

A key of a map, or a value of a set, needs `hash :: method () -> u64` and `==`. `std/prelude/collections/hash.sd` gives
a hash to all the integer types, `f32`, `f64`, `bool` and `string` (FNV-1a), and has `hashU64` and `hashCombine` for
your own.

**Structs and enums have one without writing it.** A struct is compared with `==` member by member, and a struct
without a `hash` method gets one made the same way, of the hashes of its members:

```odin
Point :: struct { x, y: int; }
seen: Set<Point>;               // p.hash() is hashCombine(p.x.hash(), p.y.hash())

Suit :: enum { hearts, spades } // s.hash() is hashU64(s as u64)
```

* Integers, enums and pointers are `hashU64(m as u64)`, bools, floats and strings their own `hash`, and a struct member
  its `hash`, or one made of its members in turn. So equal values always have the same hash.
* A struct's own `hash` method wins. Write one to hash only some members, or for speed.
* A struct with an `operator ==` of its own doesn't get one, as hashing its members could tell values apart that its
  `==` says are equal: `Type Name has no method 'hash', and has an operator == of its own`. Give it a `hash` that
  agrees with its `==`.
* Nor does a struct with a member that `==` can't compare, e.g a fixed array: `Type Grid has no method 'hash', and one
  can't be made of its members: cells is a [4]int`.
* How it works: the typer makes `x.hash()` of such a struct into the combined expression (`default_struct_hash()` in
  `src/typer.c`), and gives a receiver that isn't a variable, e.g `points[i].hash()`, to `hashMembers(x)` of the prelude,
  so it is computed once.

## Allocators

`List` and `Map` get their memory through `allocator: Allocator`, or the allocator of the thread when it is null.
`Allocator` is an interface, so any type with its methods is one, e.g `list.allocator = &arena` (see
`docs/allocators.md`):

```odin
Allocator :: interface {
    allocate   :: method * (size: i64, align: i64) -> *void;
    resize     :: method * (memory: *void, oldSize: i64, newSize: i64, align: i64) -> *void;
    deallocate :: method * (memory: *void, size: i64, align: i64);
}
```

There are no destructors, so call `free()` when a collection is no longer needed.

## Not supported yet

* `map` and `filter` style methods, which need methods with type parameters of their own.
* Hashing for pointers and enums without writing a `hash` method.
* `remove` on a map is O(n), as it keeps the order of the entries.
