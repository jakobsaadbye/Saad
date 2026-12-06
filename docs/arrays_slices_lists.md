# Arrays, slices and lists

Saad has three ways to hold a row of values. They look alike, so this is what tells them apart:

| | Fixed array `[N]T` | Slice `[]T` | List `[..]T` (`List<T>`) |
| --- | --- | --- | --- |
| What it is | `N` values, in place | A view: a pointer to values and a count | Values in memory of its own, that grows |
| Its size | Part of the type, known when compiling | Set when it is made | Changes: `add`, `removeAt`, ... |
| Where the values are | Where the array is, e.g on the stack or in a struct | In something else: an array, a list or memory | In memory of its allocator |
| Assigning it | Copies the values | Copies the view, not the values | Copies the list (the same memory: see below) |
| Freeing | Nothing | Nothing: the owner frees | `free()`, or the arena it is in |
| e.g | `xs := [3, 1, 2];` | `s: []int = xs;` | `l: [..]int = [3, 1, 2];` |

C# has the same three: an array, `Span<T>` and `List<T>`.

## A slice is a view

A slice has no values of its own. It sees the values of an array, a list or other memory, so a change through it is a
change of those:

```odin
arr := [3, 1, 2];
view := arr.toSlice();     // or view: []int = arr;
view.sort();               // sorts arr: arr is [1, 2, 3]
view[0] = 10;              // arr[0] is 10
```

This is also what happens when a function takes a slice: `sortScores :: (xs: []int) { xs.sort(); }` sorts the array
or the list that the caller passes. A function that only reads its slice leaves it as it was.

* A slice of a list is good until the list grows, as growing can move its values to new memory.
* A slice of a constant array, e.g `Nums :: [5, 4, 6];`, is of a copy: a constant doesn't change, so `Nums.sort()`
  sorts a copy and `Nums` stays `[5, 4, 6]`. Use `Nums.toList()` or `Nums.sorted()` to keep the sorted values.

## Converting between them

| From \ To | Slice | List |
| --- | --- | --- |
| Fixed array | `arr.toSlice()`, or where a `[]T` is wanted | `arr.toList()` (a copy) |
| Slice | | `s.toList()` (a copy) |
| List | `l.toSlice()`, or where a `[]T` is wanted | `l.copy()` or `l.toList()` (a copy) |

There is no `toArray()`: the size of a fixed array is part of its type, which must be known when compiling, and the
count of a slice or a list is only known when the program runs.

`s.slice(from, to)` is a part of a slice, an array or a list, as a slice: a view, like the others.

## Methods

The methods of slices work on all three: they are written in `Iterable` and `Sequence`
(`std/prelude/collections/interfaces.sd`), which slices implement in `std/prelude/slices.sd` and `List` with
`@implements(Sequence<T>)`. On a list, or another collection with `@implements`, they work on its `elements()`.
That holds through a pointer too, e.g `self.sort()` in a method of the collection. A method of the collection's own,
e.g `List.indexOf`, wins over the one of slices. An editor says which is which: the methods of slices that it offers on
a collection say that they work on its `elements()`.

* Changing the values in place: `sort`, `sortBy`, `reverse`, `swap`
* Reading: `contains`, `indexOf`, `find`, `findIndex`, `some`, `every`, `countWhere`, `isSorted`, `reduce`, `slice`
* Making a new list: `sorted`, `map`, `filter`, `unique`, `toList`

A list has more, as it can grow and shrink (`std/prelude/collections/list.sd`): `add`, `insertAt`, `removeAt`,
`swapRemoveAt`, `removeWhere`, `removeLast`, `first`, `last`, `tryFirst`, `tryLast`, `isEmpty`, `reserve`, `clear`,
`copy` and `free`.

## A list is a value too

A `List<T>` is a small struct: a pointer to its values, its count, its capacity and its allocator. Assigning a list
copies that struct, so two lists then share the same values until one of them grows. Use `copy()` (or `toList()`) for
a list of its own, and pass a `*List<T>` to a function that adds to it.
