# The standard library

```
std/
  prelude/      Always there, without an import
    runtime.sd      Types for reflection (Type, TypeStruct, ...) and their methods, attributeOf and the runtime functions
    any.sd          The methods of any: reading and changing a value through its type, e.g v.member("x").setInt(1)
    allocator.sd    The Allocator interface, the heap, the allocator of the thread, and the memory of --check-memory
    thread_blocks.sd  The blocks of the @threadLocal globals of each thread
    collections/    the namespace collections: List<T> ([..]T, list.sd), Map<K, V> (map.sd), Set<T> (set.sd), Optional<T> (optional.sd),
                    the hashes of keys (hash.sd) and the collection interfaces (Iterable<T>, ..., interfaces.sd)
    slices.sd       Slices are Sequences, so they have sort, reverse, indexOf, contains, ... (collections/interfaces.sd)
    ast.sd          The namespace ast: the nodes of the tree of a Code, e.g of a lambda given for a Code<F> (see docs/compile_time.md)
    compiler.sd     The namespace compiler: compiler.error, warning, info and hint, which report while compiling, in a
                    function with Code parameters, in eval or in the check of a CheckCalls, the attribute CheckCalls,
                    and functionChecked, which the compiler gives each checked function (see docs/compile_time.md)
    string.sd       The methods of string (slice, split, indexOf, free, ...) and of char (isDigit, isLetter, isSpace,
                    toUpper, toLower, digitValue, ...)
    errors.sd       error, err.is, newError and panic, and the functions the compiler calls to throw, e.g for a
                    null pointer (@private: only the compiler calls them)
    assert.sd       assert(condition, message) with a Code<bool> condition, and assertFailed (@private), which it calls
                    that fails with the text of its condition and the values of the two sides of a comparison
  allocators/   namespace allocators: Arena (arena.sd) and Pool (pool.sd) (see docs/allocators.md)
  c/            namespace c: bindings for the C runtime (stdio, stdlib, string)
  cli/          namespace cli: the arguments of the command line, read into a struct (cli.parseArguments<T>)
  collections/  namespace collections: PriorityQueue<T> (priority_queue.sd), smallest first
  crypto/       namespace crypto: SHA-256 and HMAC-SHA256 (sha256.sd), seal and open (seal.sd)
  errors/       namespace errors: errors.make, errors.typed and errors.wrap, which make errors (see docs/errors.md)
  dbms/         namespace dbms: run SQL and read rows into structs, dbms.Table<T> and dbms.KeyedTable<T, K> (see docs/dbms.md)
    postgres/       namespace dbms.postgres: the Postgres driver, through libpq.dll, and EntityGenerator, which writes the
                    tables of a schema as Saad files
    sqlite/         namespace dbms.sqlite: the SQLite driver, with prepared statements kept per connection
  fmt/          namespace fmt: print, sprint, StringBuilder, and FormatLike, the format check of print (check.sd)
  io/           namespace io: bytes on stdin, stdout and stderr
  encodings/    Text formats of data, imported as encodings.json or encodings.toml:
    json/         namespace encodings.json: encode, decode, parse and json.Value
  net/          namespace net: TCP connections and listeners, and TLS with OpenSSL (tls.sd)
    sys.sd          namespace net.sys: the typed bindings of Winsock and BSD sockets
    http/           namespace net.http: an HTTP/1.1 server with a router, forms, cookies, basic auth and the files of a
                    folder, and a client for http and https
  os/           namespace os: files, environment variables, processes
    windows.sd      namespace os.windows: the Windows API (threads, Sleep, ...)
  thread/       namespace thread: threads, Mutex, Condition and WaitGroup, on Windows and Linux
  web/          namespace web: endpoints, functions that are called at the url of their name with JSON
    html.sd         namespace web.html: templates of HTML pages
  vendor/       Bindings for libraries the standard library doesn't own
    raylib.sd       namespace raylib, with operators for its math types (docs/operators.md)
    raymath.sd      namespace raylib: the functions of raymath, e.g Vector2Add and MatrixMultiply
  base64.sd     namespace base64: encode and decode, also for urls
  jwt.sd        namespace jwt: JSON Web Tokens signed with HS256, made and verified
  bytes.sd      namespace bytes: Buffer, bytes written at the end and read from the front
  math.sd       namespace math
  mem.sd        namespace mem: allocate, resize, free, delete, copy, set, equal
  random.sd     namespace random
  reflect.sd    namespace reflect: Call, a function of attributedFunctions() called with values of any type
  time.sd       namespace time
```

The folders only keep things tidy: a namespace is what a file says it is (see `docs/namespaces.md`). The prelude
is imported by the compiler, the rest by `import` or `use`.

## The layers of the prelude

The prelude is built in layers. A file of a layer imports only the layers below it, so the prelude has no circular
imports, and what a file may use follows from its layer:

| Layer | Files | Imports | So it may use |
| --- | --- | --- | --- |
| 0 | `runtime.sd`, `allocator.sd`, `thread_blocks.sd`, `std/c` | only `std/c` and `runtime.sd` | C, and itself. No `List`, no `panic`, no `assert` |
| 1 | `slices.sd`, `collections/` | layer 0 | allocators, and `assert` and the panics of `errors.sd` by name (`check_literal()`), but no strings |
| 2 | `string.sd`, `ast.sd`, `errors.sd`, `any.sd` | layers 0 and 1 | lists, maps and each other |
| 3 | `assert.sd`, `compiler.sd` | layers 0 to 2, and each other | everything of the prelude, e.g `panic` and the methods of `any` |
| | every other file, e.g `std/allocators`, `std/mem.sd`, a program | all of the prelude | everything |

* Something that `List`, `Map` or `new` need goes in a low layer, e.g the `Allocator` interface in `allocator.sd`.
  Something nothing in the prelude needs, e.g `Arena` and `Pool`, goes in a namespace, which can use all of the prelude.
* The compiler imports the layers (`parse_file()` in `src/parser.c`), and calls functions of `errors.sd`,
  `allocator.sd` and `thread_blocks.sd` by name, e.g `panicNullPointer`, `checkedBase` and `newThreadBlock`
  (`errors_declaration()` in `src/ir_lower.c`). It doesn't check the pointers in these three, as the checks call them.

## fmt

```odin
fmt.print("% is % years old", name, age);          // with a newline
fmt.print("no newline", newline: false);
fmt.print("% is 100\% done", name);                // \% is a %, and %% two values
text := fmt.sprint("Score: %", score);              // like print, but returns the text
text.free();
joined := fmt.join(["a", "b", "c"], ", ");          // "a, b, c"
fmt.print("% s", fmt.fixed(12.345, 1));            // 12.3 s: a float with 1 decimal, rounded
```

A function of your own with a format and values gets the same check as `print` while compiling:

```odin
@fmt.FormatLike
log :: (format: string, args: ...any) { ... }

log("% of %", done);   // error: The format has 2 places for values, but 1 value is given
```

### StringBuilder

```odin
sb: fmt.StringBuilder;              // ready to use. fmt.newStringBuilder(1024) starts with room for 1024 bytes
sb.add("% + % = %", 1, 2, 3);       // formatted like fmt.print
sb.addLine("total: %", total);      // with a newline after it
sb.addString(name);
sb.addChar(',');
sb.addRepeated(' ', 4);             // e.g indentation
sb.addValue(person);                // a value like fmt.print writes it
sb.addFixed(3.14159, 2);            // 3.14
sb.addQuoted(name);                 // "Ada", with escapes. addQuotedChar('a') is 'a'

for n in numbers { sb.add("%, ", n); }
sb.removeLast(2);                   // the ", " after the last number

sb.length(); sb.isEmpty(); sb.endsWith("!");
text := sb.toString();              // the text, not a copy: it changes with the builder. .copy() to keep it
sb.clear();                         // empty, and keeps its memory for more
sb.free();
```

The text of a StringBuilder is always followed by a 0 byte, so `sb.buffer` can be given to C.

Values are written as they are written in Saad, so printed values can be copied back into a program:

```odin
fmt.print("%", Person{name: "Ada", age: 36});   // Person{name: "Ada", age: 36}
fmt.print("%", ["a", "b"]);                     // ["a", "b"]
fmt.print("%", Shape{circle: Circle{2.0}});     // Shape{circle: Circle{radius: 2.000000}}
fmt.print("%", "Ada");                          // Ada. A string on its own has no quotes
```

Strings in a struct, an array or a union get quotes, with `"`, `\` and newlines escaped, and a char gets single quotes
(`'a'`). An enum value is `.open`,
an anonymous struct `{w: 1.000000, h: 2.000000}`, and the variant without a value of a generic union `.none`.

## errors

```odin
import errors;

return null, errors.make("no user with the id %", id);                  // a message in a format, like fmt.sprint
return null, errors.make("no user with the id %", id, kind: NotFound);  // of a kind, for err.is(NotFound)
throw errors.make("loading % failed", path, cause: err);                // because of another error
throw errors.wrap(err, "loading %", path);                              // the same, with the kind of err
return null, errors.typed(QueryError{sql: sql}, "the query failed");    // of a type of its own, see docs/errors.md

if err.is(QueryError) { ... }                                          // an error type is a kind
q, ok := err as *QueryError;                                           // and 'as' gives it back
switch e in err { case *QueryError { ... } else { ... } }              // a case for each error type
```

Without values, the message is as it is written, so `errors.make(text)` takes a text from elsewhere as it is, also with a
`%` in it. See `docs/errors.md`.

## os

The functions that give information start with `get`, e.g `os.getCurrentDirectory()`, and names aren't shortened,
e.g `makeDirectory`. Paths are `os.Path`, see below.

```odin
text, err := os.readFile("config.txt");     // the whole file. err is an os.NotFound when it isn't there
text := os.readFile("config.txt");          // the same, and the error is thrown (see docs/errors.md)
os.writeFile("out.txt", "Hello");           // creates or replaces. An os.IOError when it can't, thrown here
os.appendFile("log.txt", "line\n");
os.fileExists("out.txt");                   // a bool: a file, and it can't fail
os.exists("images");                        // a bool: a file or a folder
os.renameFile("out.txt", "new.txt");
os.copyFile("a.txt", "b.txt");              // replaces b.txt if it is there
_ := os.removeFile("new.txt");              // taken: a file that isn't there isn't thrown
info := os.getFileInfo("main.sd");          // see FileInfo below

os.isDirectory("images");                   // a bool
os.makeDirectory("out");                    // also fine when it was there before
os.makeDirectoryAll("build/debug/obj");     // and the folders it is in, like mkdir -p
os.removeDirectory("build/tmp");            // only an empty folder. An os.IOError when it has files
names, err := os.listDirectory("images");   // the names in a folder, sorted, without . and ..

os.getCurrentDirectory();                   // the folder relative paths start from, an os.Path
os.setCurrentDirectory("build");
os.getExecutablePath();                     // e.g C:\Saad\bin\saad.exe, of the program that runs
os.getHomeDirectory();                      // USERPROFILE, or HOME on Linux
os.getTempDirectory();                      // without a separator at the end
os.getProcessorCount();                     // logical processors, e.g for how many threads to start

home, found := os.getEnv("HOME");
os.setEnv("LANG", "C");                     // for this process and what it runs; "" removes it
code := os.run("echo hi");                  // runs a shell command, returns its exit code
text, code := os.output("git status");      // runs a shell command, returns what it wrote and its exit code
args := os.args();                  // the command line, args[0] is the program
os.exit(1);
```

### Paths

`os.Path` is a `newtype` of `string`, so it has methods of its own. A string written in the program is one, e.g
`os.readFile("config.txt")` or `path == "build/out.exe"`, and another string is made one with a cast, e.g
`args[1] as os.Path`. `path.toString()` gives the string back. Both `/` and `\` are separators, and the methods work on
the text only:

```odin
p := os.joinPath("build", "debug", "out.exe"); // build/debug/out.exe, without double separators
p.join("symbols", "out.pdb");                  // build/debug/out.exe/symbols/out.pdb
p.getBaseName();                               // out.exe
p.getDirectoryName();                          // build/debug, or . when there is no folder
p.getExtension();                              // .exe, or "" when there is none, also of .gitignore
p.withExtension(".pdb");                       // build/debug/out.pdb. "" removes it
p.isAbsolute();                                // false. True for /usr, C:\Saad and \\server\share
os.getExecutablePath().getDirectoryName().join("data");   // a folder next to the program
```

### FileInfo

`os.getFileInfo(path)` gives the same struct on Windows and Linux. What a system doesn't record is empty, e.g the
attributes `.system` and `.archive` on Linux. A symlink isn't followed: the information is of the link itself.

```odin
info.size                 // in bytes, 0 for a folder
info.attributes           // os.FileAttributes, an enumflags, e.g info.attributes.has(.readOnly | .hidden)
info.created              // time.Time. On Linux, where the file system doesn't record it, when its information last changed
info.accessed             // time.Time
info.modified             // time.Time, e.g to build something again only when its source changed
info.linkCount            // the names (hard links) of the file, usually 1
info.fileId               // unique on its volume. Two paths are the same file when fileId and volumeId are equal
info.volumeId
info.isDirectory()        // and isSymlink(), isHidden() and isReadOnly()
```

The attributes are all of Windows': `readOnly`, `hidden`, `system`, `directory`, `archive`, `device`, `temporary`,
`sparse`, `symlink` (also another reparse point, e.g a junction), `compressed`, `offline`, `notContentIndexed`,
`encrypted`, `integrityStream`, `virtual`, `noScrubData`, `pinned`, `unpinned`, `recallOnOpen` and `recallOnDataAccess`.
Linux has `directory`, `symlink`, `readOnly` (no one may write it), `hidden` (a name that starts with a `.`) and `device`.

`os.output` runs the command with cmd.exe and puts it in quotes first, so a command that starts with a quoted path
works, e.g `os.output("\"C:/Program Files/tool.exe\" \"my file.txt\"")`.

`os.windows` has the bindings for the Windows API, e.g `CreateThread`, critical sections, condition variables,
`Sleep`, `GetStdHandle`, `ReadFile` and `WriteFile`.

## cli

The command line, read into a struct. `cli.parseArguments<T>()` reads the arguments of the program into a struct, whose members are the options:

```odin
Difficulty :: enum { easy, normal, expert }

@cli.Options(about: "Runs games of bots, and says how they did")
Options :: struct {
    @cli.Arg(help: "The bots of each game", short: "b", min: 1, max: 8)
    botCount := 4;                       // --botCount 6, --botCount=6 or -b 6
    games := 3;
    seed: u64 = 1;
    peaceful: bool;                      // --peaceful, a flag (--peaceful=false too)
    difficulty := Difficulty.expert;     // --difficulty easy, by the name of the value
    look: f32 = 0.5;
    genome: ?string;                     // null when it isn't given
    tags: [..]string;                    // --tags a --tags b
    @cli.Arg(positional: true, help: "Replays to watch")
    files: [..]string;                   // the values given without a name
    byDifficulty: [3]Stats;              // not an option: a fixed array isn't read from the command line
}

options, err := cli.parseArguments<Options>();
if err != null {
    fmt.print("%", err.message);   // e.g --botCount is from 1 to 8, not 9. --help lists the options
    os.exit(2);
}
```

* The name of an option is the name of the member: `botCount` is `--botCount`. `@cli.Options(naming: .kebab)` names
  all the options of the struct in kebab case, `--bot-count`, and `.snake` in snake case, `--bot_count`. An option
  can be named otherwise with `@cli.Arg(naming: .kebab)`, or with `@cli.Arg(name: "bots")`. A `_` at the end of a
  member, e.g `for_`, is left out. A member that isn't given keeps its default.
* A member is an option when its type can be read from text: `bool`, the integers (checked against the size, e.g an
  `i8` is -128 to 127), `f32` and `f64`, `string`, an enum (its value names, without case, `_` or `-`), an optional of
  one of them, and a list `[..]T` or slice `[]T` of them, which gets a value for each time the option is given. Other
  members are left alone.
* `@cli.Arg` on a member: `name` instead of the name of the member, `naming` instead of the naming of the struct, `short` (a letter, for `-b`), `help`, `required`,
  `positional` (given without a name, in the order of the members; a list takes all that are left), `min` and `max`
  of a number, and `skip`.
* `@cli.Options` on the struct: `about` (what the program does, at the top of the help), `name` (of the program in
  the help, instead of the name of the file it was started as) and `naming` (`.camel`, the default, `.kebab` or
  `.snake`).
* `--help` or `-h` prints the help and ends the program. `--` ends the options: what comes after are values.
  `-5` is a value, not an option.
* A mistake gives an error of the kind `cli.UsageError`, whose message says what is wrong, e.g `Unknown option '--bots'
  (did you mean --botCount?)`, and that `--help` lists the options.
* `cli.wasGiven(&options, &options.seed)` says if an option was given on the command line, rather than having its
  default, also when it was given the same value as the default. It is about the last arguments read into a struct of
  that type. A member `seed: ?u64` says it too, as it is null when it isn't given, but then it has no default.
* A member that is set in code instead, e.g from the options, takes `@cli.Arg(skip: true)`.
* `cli.parseArgumentsFrom<T>(arguments)` reads given arguments, without the program, e.g for a test. `--help` gives an
  error of the kind `cli.HelpRequested` there, whose message is the help. `cli.helpOf<T>()` gives the help.

The help of the struct above:

```
Runs games of bots, and says how they did

Usage: race [options] [files...]

Options:
  -b, --botCount <n>                The bots of each game (1 to 8, default 4)
      --games <n>                   (default 3)
      --seed <n>                    (default 1)
      --peaceful
      --difficulty <easy|normal|expert>
                                    (default expert)
      --look <number>               (default 0.5)
      --genome <text>
      --tags <text>                 (can be given more than once)
  <files>                           Replays to watch
  -h, --help                        Shows this help
```

## io

Bytes on the standard streams, for a program that another program talks to, e.g the language server (`lsp/`):

```odin
line, ok := io.readLine();      // without "\n" or "\r\n". ok is false at the end of the input
body, ok := io.read(52);        // exactly 52 bytes
waiting := io.hasInput();       // bytes have arrived, so a read won't wait
io.write("hello\n");            // stdout, nothing added
io.writeError("a log line\n");  // stderr
```

The input is binary, so `\r\n` stays as it is. `fmt.print` goes through the C runtime, which has its own buffer, so
don't mix it with `io.write`.

## time

Dates and times like the time package of Go:

```odin
t := time.now();                                // a time.Time, in UTC
birthday := time.date(1815, 12, 10);             // also hour, minute, second, nanosecond and offset
t.year(); t.month(); t.day(); t.hour(); t.weekday(); t.yearDay();

due := t.add(90 * time.Minute).addDate(0, 1, 0); // a Duration is nanoseconds: an i64
waited := due.sub(t);                            // a Duration
if due.after(t) { ... }                          // also before, equal and compare
fmt.print(time.durationText(waited));            // e.g 1h30m0s

fmt.print(t.format("Mon 2 Jan 2006 15:04"));     // Go's layout of Mon Jan 2 15:04:05 2006 -07:00
fmt.print(t.format(time.RFC3339));               // also DateTime, DateOnly and TimeOnly
parsed, ok := time.parse("2026-11-02 10:15:00.25+01");   // RFC 3339 and ISO 8601, like Postgres writes them
copenhagen := t.inOffset(3600);                  // the same instant, shown at +01:00
today := time.local().format(time.DateOnly);     // now in the zone of the computer, also time.localOffset()

seconds := t.unix();
again := time.fromUnix(seconds);
elapsed := time.since(start);
```

* A `Time` is seconds since January 1, 1970 UTC, the nanoseconds after them, and the offset of the zone it is shown
  in. There are no named zones yet, only offsets. The zero `Time` is January 1, 1970 UTC.
* `==` compares the zone too; `equal` compares the instant.
* `fmt` prints a `Time` as RFC 3339 text, and `json` writes and reads it as a string. `dbms` reads timestamp and date
  columns into it.
* The layouts of `format`: `2006 06` year, `01 1 Jan January` month, `02 2 _2` day, `002` day of the year,
  `Monday Mon` weekday, `15 03 3` hour, `04 4` minute, `05 5` second, `PM pm`, `.000` (or `.999` without zeros at the
  end) fractions, `-07:00 -0700 -07` the offset, and `Z07:00 Z0700 Z07` with `Z` for UTC.

For measuring and waiting:

```odin
start := time.clock();              // seconds, high resolution
time.sleep(100);                    // milliseconds

watch := time.startStopwatch();
...
fmt.print("took % ms", watch.milliseconds());   // also seconds() and restart()
```

## bytes

`bytes.Buffer`: bytes that are written at the end and read from the front, like Go's `bytes.Buffer` and `bufio`, e.g
the bytes of a socket.

```odin
buffer: bytes.Buffer;                      // Ready to use, or bytes.newBuffer(capacity, allocator)
space := buffer.space(4096);               // Room at the end ([]u8), to read into
buffer.wrote(n);                           // The n bytes that were read into it
line, found := buffer.readLine();          // Without \n or \r\n. found is false when the line isn't all there
headers, ended := buffer.readUntil("\r\n\r\n");
body, ok := buffer.read(length);
```

* Writing: `write(text)`, `writeByte(b)`, and `space(n)` with `wrote(n)`.
* Reading: `read(n)`, `readUntil(separator)`, `readLine()`, `readByte()`, `peekByte()` and `skip(n)`. A read gives
  a view of the buffer, without a copy, so it changes when the buffer does: `copy()` it to keep it. Nothing is read
  when the bytes aren't all there yet.
* `unread()`, `available()`, `toString()`, `clear()`, `compact()` and `free()`. When it grows, the bytes that are
  read are dropped first.

## net

TCP over IPv4, on Windows (Winsock) and Linux (BSD sockets).

```odin
listener := net.listen(":8080");         // ":0" lets the system choose the port: listener.addr.port
conn := listener.accept();
n, err := conn.read(buffer);              // []u8. n is 0 with net.Closed when the other end closed
conn.write("hello\n");
conn.setReadTimeout(5000);                // Milliseconds. A read that waits longer gives net.Timeout
conn.close();

conn := net.dial("example.com:80");
addr := net.resolve("localhost", 80);     // net.Addr: ip and port, toString() is 127.0.0.1:80
```

* Errors are of the kinds `net.Timeout`, `net.Closed`, `net.Refused`, `net.InUse` and `net.NetError`.
* `listener.close()` wakes an `accept()` that waits, which gives `net.Closed`.
* `net.Poll` waits until one of many sockets can be read: `p.add(conn.socket)`, `n := p.wait(milliseconds)` and
  `p.ready(i)`.
* `net.Poller` waits for many non-blocking sockets at once, e.g for a server with thousands of connections: epoll on
  Linux, where a wait costs the same for 10 or 100,000 sockets, and `WSAPoll` on Windows. `p := net.newPoller()`,
  `p.add(socket, data, write: false, exclusive: false)`, `p.modify(...)`, `p.remove(socket)`, and
  `for e in p.wait(milliseconds)`, where an `Event` has the `data` the socket was added with, and `readable`,
  `writable` and `closed`. `exclusive` wakes only one of many pollers that wait for the same listener.
* Non-blocking sockets: `listener.setNonBlocking()` and `conn.setNonBlocking()`, then `listener.tryAccept()` (null
  when no connection waits), `conn.tryRead(buffer)` (0 without an error when nothing has come) and
  `conn.tryWrite(data)` (how many bytes the connection took). `conn.setNoDelay()` sends small writes at once.
* `net.listen(address, backlog: 1024, reusePort: true)` lets more sockets, e.g of more processes, listen at the same
  port, and Linux shares the connections between them. `net.raiseOpenFileLimit()` lets the process open as many
  sockets as the system allows (the soft limit up to the hard one), and gives how many.
* The bindings are in `net.sys`, with the structs of the headers written out for both systems (`SockAddrIn`,
  `AddrInfo`, `WsaData`, `TimeVal`) and the types of the calls named (`Socket`, `Length`, `AddrLength`).
* `conn.startTls(host)` starts TLS as a client of the host (`tls.sd`): the handshake checks that the certificate is of
  the host and signed by a certificate authority of the system, and read and write are encrypted afterwards. A
  failure is a `net.TlsError`, e.g "the certificate isn't valid: self-signed certificate". It uses OpenSSL 3, which
  is loaded when TLS is first started, so a program without TLS doesn't need it: on Windows the DLLs
  `libssl-3-x64.dll` and `libcrypto-3-x64.dll` next to the program or on the PATH, on Linux libssl.
  `SSL_CERT_FILE` and `SSL_CERT_DIR` give other certificate authorities, e.g of a test.
* IPv6 and UDP aren't there yet.

## net.http

HTTP/1.1, like Go's `net/http`: a `Router` routes requests to handlers, a `Server` answers them with an event loop on
each of its threads, and a client sends requests.

```odin
import net.http;

showPost :: (w: *http.ResponseWriter, r: *http.Request) {
    id := r.pathValue("id");
    page, given := r.queryValue("page");    // Of ?page=2, decoded
    kind, _ := r.header("Content-Type");     // Without case
    w.setHeader("Content-Type", "application/json");
    w.writeHeader(201);                      // 200 when it isn't set
    w.write(json.encode(post));
}

router: http.Router;
router.handle("GET /posts/{id}", showPost);
router.handle("POST /posts", createPost);
router.handle("/static/", files);           // Every path below /static/
http.listenAndServe(":8080", &router);

response := http.get("http://localhost:8080/posts/1");
defer response.free();
// response.status, response.body, response.header("Content-Type")
response = http.post(url, "application/json", body);
response = http.request("PUT", url, headers, body);
```

* **Patterns:** `[METHOD ]/path`. A segment `{name}` matches any segment, and a path that ends with `/` matches
  every path below it. The pattern with the most segments that are written out wins. `GET` also answers `HEAD`.
  A path that matches with another method gives a 405 with `Allow`, and no match a 404 (or `router.notFound`).
* **Responses:** a handler writes into a buffer, and the response is sent when it returns, with `Content-Length`.
  `w.error(status, text)` and `w.redirect(url)` help. A handler that throws gives a 500, and the error is written to
  stderr (`server.log`); the server goes on.
* **Server:** `server.listen(address)`, then `server.serve()`, which returns after `server.shutdown()`. Fields:
  `router` or `handler`, `workers` (0 is 2 for each processor, at least 4), `readTimeout`, `writeTimeout` and
  `idleTimeout` (milliseconds), `limits` (`headBytes`, `bodyBytes`), `reusePort` (other processes may listen at the
  port too, Linux) and `maxConnections` (of each worker; 0 is what the open files of the process allow). Bodies can
  be `Content-Length` or chunked. Bad requests get 400, 413, 431, 501 or 505.
* **Workers are event loops.** Each worker is a thread with a `net.Poller` (epoll on Linux) of its own connections
  and of the listener, on non-blocking sockets. It reads what has come, answers the requests that are whole in order
  (also pipelined ones), and writes the responses of a round of events after all of its requests are answered, so
  the handlers run one after the other with the caches of the processor, instead of between writes, which run the
  network stack of the system. What the client doesn't take is sent when it can take more, and the connection's next
  requests wait until then. A request is answered by the thread that read it, so nothing
  is handed between threads. A handler runs to its end on its worker, so one that waits long, e.g for another
  server, holds up that worker's other connections: there are more workers than processors for that.
* **Connections** cost no thread, and an idle one keeps no buffer: only a struct of about 100 bytes. The part of a
  request that came, and the part of a response that the client didn't take, are kept until they are whole. The
  server raises the open file limit of the process (`net.raiseOpenFileLimit()`), and a worker that has
  `maxConnections` stops accepting until one closes. Timeouts close a connection whose request doesn't come whole
  (`readTimeout`), whose response isn't taken (`writeTimeout`) and an idle one (`idleTimeout`).
  `tools/bench/web_bench.sd` measures it. On one core of a 4-core machine, a handler that writes a short text
  answers about 160,000 requests a second over 100 connections, and 88,000 over 5,000 (`wrk`).
* **Memory:** the texts of a request are in an arena of the connection, freed when the handler returns. `copy()`
  what is kept for longer.
* **Client:** `get`, `post` and `request`, a connection for each request, to `http://` and `https://` urls (TLS of
  `net`). The texts of a response are freed with `response.free()`. The server has no TLS: put it behind a proxy, e.g
  Caddy or nginx, for https.
* **Proxies:** the client goes through the proxy of `http_proxy` for `http://` and of `https_proxy` for `https://`
  (or their uppercase names), as curl does. https goes through a tunnel (`CONNECT`), and TLS checks the host's own
  certificate through it; http sends the whole url to the proxy. A proxy url may be without `http://`, and its
  `user:password@` is sent as `Proxy-Authorization: Basic`. The hosts of `no_proxy` (a comma list, e.g
  `localhost, .internal.org, *`) go straight to the host, and a host matches its subdomains too
  (`http.bypassesProxy(host, list)`). `http.useProxies = false` turns it off.

What a site needs of a request (`forms.sd` and `files.sd`):

```odin
name, found := r.formValue("name");         // Of a <form method="post"> (urlencoded), else of the query
lang, _ := r.cookie("lang");
w.setCookie(http.Cookie{name: "lang", value: "de", maxAge: 3600, httpOnly: true});
user, password, ok := r.basicAuth();
if !ok || !http.equalSecret(password, secret) { w.requestBasicAuth("Admin"); return; }   // 401, the browser asks
link := fmt.sprint("/confirm?token=%", http.escapeUrl(token));   // Like encodeURIComponent

router.handle("GET /{$}", home);              // Only /, not every path below it
router.handleFiles("/", "public");            // The files of a folder, for the paths that no other route has
```

* `handleFiles(prefix, folder)` answers `GET` and `HEAD` with the file and its `Content-Type`
  (`http.contentTypeOf(path)`), and `Cache-Control: public, max-age=3600`. A path that isn't a file of the folder,
  e.g a folder or one with `..`, goes to `router.notFound`. `http.serveFile(w, r, path)` sends one file.
* A request has the `router` and the `route` that routed it, e.g for a `server.handler` that logs each request and
  then calls `router.serve(w, r)`.

## web

Routers: a backend whose endpoints are functions. A request comes in at the root router, goes through the routers on
its path, is answered by a handler, and goes back out the same way. A router has a path, routers inside it, handlers,
and three hooks: `onEnter`, `onLeave` and `onError`. What a program does with them, e.g signing in, roles or logging,
is the program's own code.

```odin
import web;

Session :: struct {
    @embed base: web.Session;    // request, response, app, route and arguments
    service: *Service;           // What lives as long as the program
    db:      database.Database;  // What each request gets
    user:    *User;
}

@web.handler
getPosts :: (session: *Session, authorId: int) -> [..]Post { ... }

@web.handler
createPost :: (session: *Session, post: Post) -> Post, error { ... }

main :: () {
    root := web.newRouter(Session{service: &service});   // Each request's session starts as a copy of this
    root.onEnter(openDatabase);                          // On the way in, e.g to give the session a connection
    root.onLeave(closeDatabase);                         // On the way out, also when something threw
    root.onError(writeError);                            // Every error no router inside handled

    api := root.router("/api");
    api.handle(.get, getPosts);                          // GET /api/getPosts?authorId=2

    writers := api.router();                             // The same path, hooks of its own
    writers.onEnter(signIn);                             // Throws web.Unauthorized: nothing inside runs
    writers.handle(.post, createPost);                   // POST /api/createPost
    writers.handle(.delete, deletePost, path: "/posts/{id}");

    root.listenAndServe(":8080");
}
```

```
GET  /api/getPosts?authorId=2                         -> [{"id": 1, ...}]
POST /api/createPost   {"post": {"title": "Hi"}}      -> {"id": 3, "title": "Hi"}
```

* `web.newRouter(template)` makes the root router of an app. `router(path := "")` makes one inside a router: its path
  is added to its parent's, and its hooks run inside its parent's. A router has one of each hook: a second is an error.
* `handle(method, function, path := "")` answers a method (`.get`, `.post`, `.put`, `.patch`, `.delete`) at the
  router's path and the function's name, or at the path given. The function has an attribute, e.g `@web.handler`, so
  web can read its parameters: any attribute does, e.g a program's own `@rpc`. Its first parameter is the router's
  `*S`, its other parameters can come from JSON, and its results can be written as JSON. What is wrong stops the
  program when it is added, not at a request, e.g `The parameter job of the handler run can't come from JSON:
  Job.callback is a function`. `web.functionOf(f)` and `web.handlerProblem(f, sessionType)` are the checks.
* The hooks take the router's `*S`, checked when compiling. For a request, the `onEnter`s run from the root to the
  handler's router, then the handler, then the `onLeave`s the other way, for every router whose `onEnter` ran, also
  when it threw.
* An error, thrown or given, goes out the same way to the nearest router with an `onError`, its own `onEnter`'s
  included. When the `onError` returns, the error is handled and it has written the response, e.g with
  `web.writeError(session.base.response, err)`; when it throws, that error goes on outward. Without any, web writes
  `{"error": message, "kind": kind}` with the status of its kind: `web.BadRequest` 400, `web.Unauthorized` 401,
  `web.Forbidden` 403, `web.NotFound` 404, `web.Conflict` 409, others 500 (`web.statusOf(err)`). A 500 doesn't tell
  what went wrong, e.g of a database: its message is "Internal Server Error", and the error is written to stderr
  (`app.server.log`). `web.badRequest(format, args...)`, `web.unauthorized`, `web.forbidden`, `web.notFound` and
  `web.conflict` make such an error, e.g `throw web.notFound("post % isn't there", id)`.
* A path without a handler goes through the root, as every request: its `session.base.route` is null, and its error
  is `web.NoRoute` (404). Another method at the path is `web.MethodNotAllowed` (405, with `Allow`).
* GET takes the parameters from the query (a string as it is, other types as JSON, e.g `?ids=[1,2]`), the other
  methods as the members of a JSON object in the body, and a `{segment}` of the path is the parameter of its name, `%XX` decoded (`/files/12%3Aab` is `12:ab`). A
  parameter that isn't there is a 400, unless it has a default, e.g `page := 1`, or is an optional (`?int`). A default
  must be known when compiling, e.g a number, a string or a constant. The errors of web itself have kinds of their
  own: `web.MalformedJson`, `web.MissingParameter`, `web.InvalidParameter`.
* The result is JSON: the value, an array of the values when there are more, or `null`. `session.response.status =
  201` gives it another status.
* `root.useJson(json.SnakeCase)`: `likeCount` is written as `like_count`, and a parameter `pageSize` is read from
  `page_size`.
* The session is new for each request, a copy of the template, so what lives as long as the program, e.g its settings
  and a `dbms.Pool`, is reached through `session.service` and not through a global. Its `web.Session` is the
  request's own: `route` is the handler it is for. The session is freed with the request: while it runs, the
  allocator of the thread is the arena of the request, so what a handler allocates, also its result, is freed after
  the response. Give what lives longer the heap, e.g `post.title.copy(mem.heap())`. A `dbms.Pool` gives each session
  a connection (see `docs/dbms.md`).
* `root.app.server` is the `http.Server`, e.g `root.app.server.workers` or `root.app.server.shutdown()`, and
  `root.app.routes` every handler, e.g to print them or to make a TypeScript client of their names, parameters and
  results.
* It is built on `attributedFunctions()` and calls the handlers with a `reflect.Call` (see `docs/reflection.md`).

### A format of its own, e.g an RPC envelope

An `onEnter` can give the parameters itself in `session.base.arguments`, a JSON object read in place of the body or
the query, and `onResult` writes the results of the handlers under a router itself. So a router can take a format of
the program's own:

```odin
// POST /rpc/createPost  {"method": "createPost", "params": {"post": {...}}}  ->  {"result": {...}}
readEnvelope :: (session: *Session) {
    body, err := json.parse(session.base.request.body);
    if err != null { throw web.badRequest("The body isn't JSON"); }
    if body.get("method").asString() != session.base.route.name { throw web.badRequest("The method isn't the path's"); }
    session.base.arguments = body.get("params");
}

writeEnvelope :: (session: *Session, result: string) {
    session.base.response.setHeader("Content-Type", "application/json");
    session.base.response.write(sprint("{\"result\":%}", result));
}

rpc := root.router("/rpc");
rpc.onEnter(readEnvelope);
rpc.onResult(writeEnvelope);
rpc.handle(.post, createPost);
```

A handler whose result is a `web.File` answers with a file instead, also under a router with `onResult`:

```odin
@web.handler
receipt :: (session: *Session, id: i64) -> web.File {
    return web.File{name: "receipt.pdf", contentType: "application/pdf", data: pdfBytes(id)};
}
```

`data` is the bytes. `contentType` is `application/octet-stream` when empty. The browser saves the file under `name`,
which can have any characters; `inline: true` shows it instead, e.g an image.

### Files

`root.serveFiles(folder)` answers GET of the paths without a handler with the files of a folder, e.g the built site of
a single page app. A path whose last segment has no `.` that isn't a file gets `index.html`, so the site routes it
itself; no file is served under the path of a router with handlers, e.g `/api/nope` is a 404. A file whose name has a
hash, e.g `main-AB12CD34.js`, is kept by the browser for a year, the others are `no-cache`. A file has an ETag, and a
`file.gz` next to it is sent to a browser that takes gzip. Files are sent without a session: no hooks run for them.

## web.html

HTML pages with the values of the program, in the syntax of Jinja and Nunjucks (`std/web/html.sd`):

```odin
import web.html;

templates := html.newTemplates("views");
templates.addFilter("pretty_date", prettyDate);             // {{ booking.from | pretty_date }}
templates.addFunction("__", translate);                     // {{ __("Forside") }}
templates.setGlobal("BASE_PATH", html.Value{text: ""});

Page :: struct { title: string; posts: [..]Post; }
templates.respond(w, "posts.html", Page{"Posts", posts}, &context);   // Or html, err := templates.render(...)
```

```html
{% extends "base.html" %}
{% block content %}
  {% for post in posts %}<a href="/posts/{{ post.id }}">{{ post.title }}</a>{% else %}No posts{% endfor %}
  {% include "footer.html" %}
{% endblock %}
```

* `{{ value }}` is escaped for HTML (`& < > " '`), unless it is html, e.g of the filter `safe` or a macro.
* The names are the members of the data (a struct, read with reflection), the variables of `for`, `set` and macros,
  and the globals. Members of structs, lists, slices, arrays, pointers, optionals and enums (their name) can be read;
  a name that isn't there is none and writes nothing.
* Tags: `if`/`elif`/`else`, `for` (with `loop.index`, `loop.first`, `loop.last`, ...) and `else`, `set`, `include`,
  `extends` and `block`, `macro` with defaults and named arguments, `{# comments #}`, and `{%-`/`-%}` to remove white
  space. Operators: `== != < > <= >=`, `and or not`, `+ - * / %` and `~`.
* Filters (`html.Filter`) and functions (`html.TemplateFunction`) of the program get a `*html.Call`, with the arguments
  and the context given to `render`, e.g the language of the request. `html.dataOf<T>(value)` reads a value of the
  program, e.g a `time.Time`. Built in: `range()`, and `safe`, `escape`, `length`, `default`, `upper`, `lower`,
  `trim` and `join`.
* The templates are read once. `templates.cache = false` reads them for each render, e.g while writing them. A
  template that fails is a `html.TemplateError` with the file and the line; `respond` makes it a 500.

## thread

Threads, and what they share safely. On Windows (`CreateThread`, `SRWLOCK`, `CONDITION_VARIABLE`) and Linux
(`pthread`), with `#if` (see `docs/compile_time_if.md`).

```odin
import thread;

work :: (job: *Job) {
    ...
    job.group.done();
}

group: thread.WaitGroup;
group.add(jobs.count);
for i in 0..jobs.count {
    t := thread.spawn(work, &jobs[i]);   // A Thread, or an error when it can't be started
}
group.wait();

counter.mutex.lock();
counter.value += 1;
counter.mutex.unlock();
```

* `spawn(function, argument)` starts a thread that runs `function(argument)`, e.g `spawn(work, &job)` for
  `work :: (job: *Job)`, and `t.join()` waits for it to end. `start(function)` runs a function without an argument.
  An error that the function doesn't catch ends the program, with its trace, like one in `main`.
* `Mutex` (`lock`, `unlock`), `Condition` (`wait(&mutex)`, `signal`, `broadcast`) and `WaitGroup` (`add`, `done`,
  `wait`). Their zero values are ready to use. Don't copy one that is in use.
* `sleep(milliseconds)`, `yield()`, `currentId()` and `processorCount()`.
* Each thread has its own `@threadLocal` globals (see `docs/namespaces.md`), e.g the error that is being thrown.

## random

Named like Python's random module. A xorshift64* generator: fast and good for games and simulations, not for
security.

```odin
dice  := random.between(1, 6);      // 1 to 6, both included
f     := random.random();           // from 0 up to but not including 1
x     := random.uniform(-1.0, 1.0); // from -1 up to but not including 1
name  := random.choice(names);      // one of them
picks := random.choices(names, 3);  // 3 of them, maybe the same one more than once
some  := random.sample(names, 2);   // 2 different ones
random.shuffle(cards);              // any slice, list or fixed array
if random.chance(0.1) { ... }       // true one in ten times
height := random.gauss(170.0, 10.0); // normal distribution with a mean and a standard deviation
bits  := random.bits();             // 64 random bits
```

* The functions use a generator that is seeded from the clock the first time it is used. `random.seed(42)` makes
  them repeatable.
* `rng := random.newRandom(42);` is a generator of your own, with the same methods: `rng.between(1, 6)`,
  `rng.choice(names)`, `rng.shuffle(cards)`, ...
* For secrets: `random.secureBytes(32)` gives random bytes of the system (`BCryptGenRandom`, `getrandom` on Linux),
  and `random.secureToken()` a text of 32 of them in base64 for urls, e.g for a link that confirms something.

## crypto

```odin
digest := crypto.sha256("hello");                  // a crypto.Digest: its 32 bytes are digest.bytes
text   := digest.hex();                            // 2cf24dba5fb0a30e...
mac    := crypto.hmacSha256("secret", "message");  // HMAC-SHA256, a Digest too
signer := crypto.newHmacSha256("secret");          // the key worked out once, for many messages
same   := signer.sum("message").equals(mac);       // in constant time

h: crypto.Sha256;                                  // data that comes in parts
h.write("hel"); h.write("lo");
digest = h.finish();
```

`crypto.equal(a, b)` compares bytes in constant time, so the time doesn't tell where they differ.

```odin
key := random.secureBytes(32);                     // kept apart from the data, e.g in an environment variable
sealed := crypto.seal(key, "a secret");            // a random nonce, the encrypted bytes and a tag
secret, ok := crypto.open(key, sealed);            // false when sealed was changed, or is of another key
```

`seal` encrypts with ChaCha20 (RFC 8439) and signs with HMAC-SHA256 (encrypt-then-MAC), with two keys that are HMACs
of the key. `crypto.chacha20(key, nonce, counter, data)` is the cipher alone.

## toml

```odin
import encodings.toml;   // toml.parse, toml.decode

Microsoft :: struct {
    clientId: string;
    tenant:   string = "organizations";   // kept when the file doesn't have it
}
Settings :: struct {
    connectionString: string;
    microsoft:        Microsoft;           // the table [microsoft]
}
text, err := os.readFile("appSettings.local.toml");
settings, err2 := toml.decode<Settings>(text);        // with the rules of json.decode, also its options
value, err3 := toml.parse(text);                       // a json.Value: tables are objects
```

Tables (`[a.b]`), arrays of tables (`[[a]]`), dotted and quoted keys, inline tables, arrays, basic, literal and
multi-line strings, integers (`_`, `0x`, `0o`, `0b`), floats, `inf`, `nan` and booleans. Dates and times are strings,
which `json.decode` reads into a `time.Time`. Errors are `toml.ParseError` and say the line, e.g
`Line 2: The key 'a' is given twice`.

## jwt

```odin
key := jwt.newKey("secret", requireExp: true);     // HS256, with the HMAC of the secret worked out once
token := key.sign("{\"sub\":\"42\",\"exp\":1893456000}");
claims, err := key.verify(token);                  // the payload, a json.Value
if err != null { ... }                             // jwt.Invalid or jwt.Expired
user := claims.get("sub").asString();
```

`verify` takes only HS256 (a token with `"alg":"none"`, or another algorithm, is `jwt.Invalid`), checks the signature
in constant time, and `exp` and `nbf` when they are there. With `requireExp`, a token without `exp` is `jwt.Invalid`.
`leeway` gives seconds for clocks that differ.

## base64

```odin
text := base64.encode("hello");                 // aGVsbG8=
bytes, ok := base64.decode(text);               // Either alphabet, with or without =
token := base64.encode(bytes, url: true);       // - and _ in place of + and /, without =
```

## Methods on slices (prelude)

Slices, fixed arrays and lists have these methods without an import. They are the methods of `Iterable` and
`Sequence` (`std/prelude/collections/interfaces.sd`), which slices implement in `std/prelude/slices.sd`. Any library
can add methods to slices the same way, with `extend []T { ... }`.

```odin
xs := [3, 1, 2];
xs.sort();                          // with <, quicksort with insertion sort for small ranges
xs.isSorted();
xs.reverse();
xs.indexOf(3);                      // -1 when not found, compares with ==
names.contains("anna");
xs.swap(0, 1);
rest := xs.slice(1);                // the elements from 1 on, without a copy; xs.slice(1, 3) is 1 and 2
```

With a function, which can be a function literal or the name of a function:

```odin
doubled := xs.map((x: int) -> int { return x * 2; });   // a new [..]int
names   := users.map(nameOf);                           // [..]string, U is inferred from nameOf
ids     := users.map<i64>(idOf);                        // or given
adults  := users.filter(isAdult);                       // the elements that it is true for, in order
total   := prices.reduce(0.0, (sum: f64, p: f64) -> f64 { return sum + p; });
user := users.find(isAdult);                            // the first one, a ?User that is empty when there is none
users.findIndex(isAdult);                               // -1 when there is none
users.some(isAdult);  users.every(isAdult);  users.countWhere(isAdult);
```

`map` and `filter` take an allocator for the new list as their last argument, e.g `xs.filter(isEven, &arena)`. Null,
the default, is the heap. A function type can leave out the names of its parameters: `(T) -> U`.

A type's own method of the same name wins, e.g `List` has its own `indexOf`, `contains` and `reverse`.

## collections

More collections than the `List` and `Map` of the prelude, for programs that ask for them with `import collections;`.

```odin
Node :: struct { cost: f32; cell: int; }
operator < :: (a: Node, b: Node) -> bool { return a.cost < b.cost; }

open: collections.PriorityQueue<Node>;   // A binary heap, by the operator < of its type
open.push(Node{4.5, 12});
open.push(Node{1.0, 7});
next := open.pop();                     // Node{1.0, 7}: the smallest. tryPop() gives a ?Node
open.peek(); open.count(); open.isEmpty(); open.clear(); open.free();
```

* `push` and `pop` are O(log n). For the biggest first, give the type (or a newtype of it) an `operator <` the other
  way around.
* `for x in queue` goes over the values in the order of the heap, not sorted. `queue.items.allocator = &arena` keeps
  it in an arena.

## json

```odin
import encodings.json;   // json.encode, json.decode, json.parse

Person :: struct {
    @json.Field(name: "first_name")
    firstName: string;
    age:       int = 18;
    tags:      [..]string;
    address:   *Address;
    extra:     json.Value;            // any JSON

    @json.Field(skip: true)
    cache: *void;

    @json.Field(omitEmpty: true)
    nickname: string;
}

text := json.encode(person);              // {"first_name":"Ada","age":36,...}
text := json.encode(person, json.Pretty); // over more lines

p, err := json.decode<Person>(text);      // err is null when it worked, otherwise a json.DecodeError, e.g "address.zip: Expected a number, but got a string"
err2 := json.decodeInto(text, &settings); // into a value that exists, which keeps what the JSON doesn't have

value, parseErr := json.parse(text);      // a json.Value of any shape
name := value.get("first_name").asString();
first := value.get("tags").at(0).asString("none");
value.toJson();
```

* `encode` and `decode` work through reflection: bool, numbers, strings, enums (by name), structs, unions,
  fixed arrays, slices, `List<T>`, `Map<string, V>`, pointers and `json.Value`. A union is the name of a variant
  without a value, e.g `"empty"`, or an object with the name and the value, e.g `{"circle": {"radius": 2}}`.
* `json.Field` is an attribute (see `docs/reflection.md`): `name` renames a member, `skip` leaves it out, and
  `omitEmpty` leaves out 0, false, "", null and things without elements.
* Optionals (`?T`) are written as their value or `null`, and `null` is read as empty. See `docs/optionals.md`.
* Decoding keeps members that are not in the JSON, so default values stay, and skips members it doesn't know.
  `decodeInto` keeps the values a value already has.
  Integers are read from the text, so an `i64` or `u64` doesn't lose digits, and they must fit their type.
* Both take options as the last argument:

  ```odin
  json.encode(person, json.Pretty);         // indent: 2
  person, err := json.decode<Person>(text, json.SnakeCase);
  json.encode(person, json.Options{indent: 4, names: .snakeCase, enumsAsNumbers: true, omitEmpty: true});
  ```

  | Option | Default | |
  | --- | --- | --- |
  | `indent` | 0 | Spaces per level. 0 writes everything on one line |
  | `names` | `.asWritten` | How member names are written and read: `.camelCase`, `.pascalCase`, `.snakeCase`, `.kebabCase`, `.upperSnake`. A name from `json.Field` is used as it is |
  | `enumValues` | `.asWritten` | The same for the values of enums |
  | `enumsAsNumbers` | false | Writes enums as numbers. Both are read |
  | `omitEmpty` | false | `omitEmpty` for every member |
  | `strict` | false | Decoding fails on members the struct doesn't have |

  The standard options are `json.Compact`, `json.Pretty`, `json.CamelCase`, `json.SnakeCase` and `json.KebabCase`.
  `json.styleName("userID", .snakeCase)` gives `user_id`: words are split where the case changes and at `_` and `-`.
* `json.Value` has `get`, `at`, `has`, `length`, `keys`, `asString`, `asNumber`, `asInt`, `asBool`, `isNull`,
  `toJson`, `clone` and `free`, and is made with `newObject`, `newArray`, `newString`, `newNumber`, `newBool`,
  `newNull`, `put` and `push`.

## dbms

`users, err := conn.query<User>("SELECT * FROM users WHERE id > $1", 10)` reads rows into structs, `conn.exec` runs
statements and `conn.queryOne` reads one row or value. `dbms.postgres` connects to Postgres. See `docs/dbms.md`.

## new

`new` makes one value in memory of its own and gives a pointer to it. The memory comes from an `Allocator`, the heap
when none is given, so a program doesn't need `malloc`:

```odin
p := new(Player);                  // a *Player with the defaults of Player, e.g health: int = 100
q := new(Player, &arena);          // from an allocator, e.g an arena
r := new Point{3, 4};              // a copy of a value, also new(Point{3, 4})
n := new(int);
mem.delete(p);                     // with the allocator it came from, e.g mem.delete(q, &arena)
```

`new(T, allocator)` is `allocateNew<T>(allocator)` and `new value` is `allocateCopy(value)`, functions of the prelude
(`std/prelude/collections/`) that take the memory with `resizeMemory`.

## reflect

`reflect.Call` (`std/reflect.sd`) calls a function of `attributedFunctions()` with values of any type, checked against its
parameters, e.g `call := f.newCall(); call.set("id", 7); call.invoke(); value := call.result(0);`. See
`docs/reflection.md`.

## math, mem, c

* `math`: the functions of C's `math.h` (`sin`, `sqrt`, `pow`, ...), and some of its own: `Pi` and `Tau`, `min(a, b)`,
  `max(a, b)` and `clamp(value, low, high)` for any type that can be compared with `<`, and for `f32` `lerp(a, b, t)`,
  `inverseLerp(a, b, value)`, `moveTowards(current, target, maxDelta)`, `sign(x)`, `toRadians(degrees)` and
  `toDegrees(radians)`.
* `mem`: memory, so the standard library and programs don't call C for it. All of it goes through an
  `Allocator`, an interface any type can be (see `docs/allocators.md`). `mem.allocate(size, allocator, align)` gives zeroed memory,
  `mem.resize(p, oldSize, newSize, allocator)` is like `realloc`, `mem.free(p, size, allocator)` frees it,
  `mem.delete(p, allocator)` frees a `new(T)`, and `mem.copy(to, from, n)`, `mem.set(to, byte, n)` and
  `mem.equal(a, b, n)` are like `memcpy`, `memset` and `memcmp`. The allocator is optional: the allocator of the
  thread when there is none. The standard library uses these and `new`; `mem` and the prelude are the only places that
  call C for memory.
* **The allocator of the thread** is what a null allocator means, e.g for `new(T)`, strings, `fmt.sprint`, lists,
  maps, `json` and `dbms`. It is the heap unless it is set: `mem.setAllocator(&arena)` sets it and gives the one before,
  and `mem.allocator()` reads it. The http server sets it to the arena of the request while a handler or an endpoint
  runs, so everything it allocates, also its result, is freed after the response, without `free`.
* A list, a map, a `StringBuilder` and a `bytes.Buffer` keep the allocator of their first memory, so they grow and
  are freed with it after the allocator of the thread changed.
* What lives longer than a request is given the heap, `mem.heap()`: `store.posts.allocator = mem.heap();` or
  `title.copy(mem.heap())` (`copy` and `free` of a string take an allocator).
* `allocators.Pool`: blocks of one size, given back one by one and given out again, e.g for the nodes of a tree:
  `pool := allocators.Pool{blockSize: sizeof(Node)}; node := new(Node, &pool); mem.delete(node, &pool);`.
* `allocators.Arena`: memory that is freed all at once, and the sizes `Kilobyte` and `Megabyte`. The zero value is
  ready to use: `arena.allocate(size)` gives zeroed memory, an arena is an `Allocator` (`&arena`) for lists, maps and
  `dbms.Connection`, and `arena.clear()` and `arena.free()` free all of it.

```odin
arena: allocators.Arena;
names: [..]string;
names.allocator = &arena;      // the list grows inside the arena
arena.free();
```
* `c`: `printf`, `fopen`, `strlen`, ... Use it when nothing else fits; for memory, use `new` and `mem`. Sizes that are
  `size_t` in C are `i64` here.
* `c.string`: a string of C, the pointer to its bytes, which end with a 0. It is passed to C like a `*u8`, and the
  bindings (`c`, `os.windows`, libpq, raylib) take and give it where C has a `char *`. A string literal is one where
  one is wanted, as its bytes end with a 0. A `string` isn't, as it doesn't have to end with a 0: `s.toCString()`
  makes a copy that does.

```odin
greet :: (name: c.string) { printf("hello %s\n", name.data); }   // A vararg of C is the pointer itself: .data

greet("Ada");                       // a literal
cs := name.toCString();             // a copy of a string, with a 0 after it
greet(cs);
cs.free();

home := getenv("HOME");             // a c.string from C
if !home.isNull() {
    text := home.toString();        // a string of the same bytes, without copying them. length() counts them
}
p: *u8 = ...;
c.string{p}.toString();             // a pointer of C, made into one
```

## Ideas for later

* `strings` with `contains`, `trim`, `replace` and `join`. (Numbers are read with `text.toInt()` and `text.toFloat()`.)
* `os.walkDir`, to visit the files of the folders in a folder too.
* `math` vectors of its own, apart from raylib's.
* `hash` (e.g fnv1a, crc32), `base64` (e.g fnv1a, crc32) and `threads` (a portable layer over `os.windows`).

The functions of the prelude that only the compiler calls, e.g `traceThrow`, the `panic...` of a failed
check and `startThreadBlocks`, are `@private`: a program doesn't see them (they aren't imported into its files), and the
compiler finds them by name in their own file. `reportUncaught` stays public, as `std/thread` calls it.
