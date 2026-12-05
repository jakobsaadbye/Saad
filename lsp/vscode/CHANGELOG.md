# Changelog

The changes of the language and the language server are in the
[changelog of Saad](https://github.com/jakobsaadbye/Saad/blob/main/CHANGELOG.md).

## 0.6.0

* Two themes in the colors of Xcode's Default (Dark) and Default (Light): **Xcode Dark (Saad)** and **Xcode Light (Saad)**.
  Calls, fields and types are Xcode's green and teal whether they are the program's or the standard library's. The
  language server now marks names of the standard library with the `defaultLibrary` modifier of semantic tokens
* The grammar marks declarations of types, functions and constants apart from their uses, and shows `// MARK:`,
  `// TODO:` and `// FIXME:` comments in bold

## 0.5.0

* Formatting with `saad fmt`: Format Document (Shift+Alt+F), and on every save, as the extension turns on
  `editor.formatOnSave` for Saad. Turn it off with `"[saad]": { "editor.formatOnSave": false }` in the settings

## 0.4.1

* Debugging on Linux links the program with tools/linux/link.sh, so programs that use libpq or OpenSSL can be debugged

## 0.4.0

* Debugging of Saad programs with CodeLLDB: F5 in a `.sd` file, breakpoints, stepping, the calls and the variables,
  with strings, lists, optionals, unions and `any` shown like Saad writes them. The configuration type is `saad`

## 0.3.1

* Highlighting of `#if` and of `OS` and `ARCH` in its condition

## 0.3.0

* The first version on the Marketplace and Open VSX. Highlighting of `try`, `catch`, `throw` and `defer`
