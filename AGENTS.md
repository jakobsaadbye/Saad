# Notes for coding agents

## When you finish a piece of work

Explain the most important changes and show the code. Showing the code is the important part.

- Show the actual code as it now is in the repository, e.g. the library function, the attribute, and how a caller uses it.
  Don't describe it in prose instead.
- Start with what a user of the language writes, e.g. `print` with its attribute, then the library code behind it, then
  compiler internals only if they matter.
- Keep it short: one heading per piece, a sentence or two, then the code. Cut unrelated lines with `...`.
- Mark what is new with a short comment, e.g. `// new`.

## Building and testing

- Build with `bash build.sh`.
- Run the tests with `bash tools/linux/runtests.sh`.
