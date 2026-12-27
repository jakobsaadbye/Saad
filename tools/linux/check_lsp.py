#!/usr/bin/env python3
"""Talks to the language server (lsp/) like an editor does, and checks its answers.

    tools/linux/check_lsp.py path/to/saad-lsp

The server is built for Linux with tools/linux/build_lsp.sh. It uses bin/saad for the index of tests/index.sd.
"""
import json, os, subprocess, sys, tempfile, threading, queue

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
FIXTURE = os.path.join(REPO, "tests", "index.sd")
failures = []

def check(condition, what):
    if not condition:
        failures.append(what)
        print("  FAIL:", what)

class Client:
    def __init__(self, server):
        env = dict(os.environ, TMPDIR=tempfile.mkdtemp())
        self.process = subprocess.Popen([server, "--compiler", os.path.join(REPO, "bin", "saad")],
                                        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env)
        self.messages = queue.Queue()
        self.next_id = 0
        self.log = []
        threading.Thread(target=self.read, daemon=True).start()
        threading.Thread(target=self.read_log, daemon=True).start()

    def read_log(self):
        for line in self.process.stderr:
            self.log.append(line.decode(errors="replace").rstrip())

    def read(self):
        stream = self.process.stdout
        while True:
            length = None
            while True:
                line = stream.readline()
                if not line:
                    self.messages.put(None)
                    return
                line = line.strip()
                if not line:
                    break
                name, _, value = line.partition(b":")
                if name.lower() == b"content-length":
                    length = int(value)
            body = stream.read(length)
            self.messages.put(json.loads(body))

    def send(self, message):
        body = json.dumps(dict(message, jsonrpc="2.0")).encode()
        self.process.stdin.write(b"Content-Length: %d\r\n\r\n" % len(body) + body)
        self.process.stdin.flush()

    def notify(self, method, params):
        self.send({"method": method, "params": params})

    def request(self, method, params):
        self.next_id += 1
        self.send({"id": self.next_id, "method": method, "params": params})
        return self.wait(lambda m: m.get("id") == self.next_id)

    def wait(self, wanted, timeout=20):
        """The next message that is wanted. Notifications before it are kept in self.notifications"""
        while True:
            try:
                m = self.messages.get(timeout=timeout)
            except queue.Empty:
                raise RuntimeError("No answer from the server. Its log:\n" + "\n".join(self.log))
            if m is None:
                raise RuntimeError("The server ended. Its log:\n" + "\n".join(self.log))
            if wanted(m):
                return m
            self.notifications.append(m)

    notifications = []

    def diagnostics_until(self, uri, wanted, tries=20):
        """The diagnostics the server sends for the file, skipping the ones of earlier changes until they are as wanted. Every
        change sends some, e.g the ones of the completions, so there can be many before"""
        for _ in range(tries):
            d = self.diagnostics(uri)
            if wanted(d):
                return d
        return d

    def diagnostics(self, uri):
        """The diagnostics the server sends next for the file"""
        for i, m in enumerate(self.notifications):
            if m.get("method") == "textDocument/publishDiagnostics" and m["params"]["uri"] == uri:
                del self.notifications[i]
                return m["params"]["diagnostics"]
        m = self.wait(lambda m: m.get("method") == "textDocument/publishDiagnostics" and m["params"]["uri"] == uri)
        return m["params"]["diagnostics"]

def uri_of(path):
    return "file://" + path

def position_of(text, line, needle, nth=0):
    """The position of the needle in the line (counting from 1), in UTF-16 units like an editor"""
    content = text.split("\n")[line - 1]
    at = -1
    for _ in range(nth + 1):
        at = content.index(needle, at + 1)
    return {"line": line - 1, "character": len(content[:at].encode("utf-16-le")) // 2}

def main():
    server = sys.argv[1]
    client = Client(server)
    text = open(FIXTURE).read()
    uri = uri_of(FIXTURE)

    print("initialize")
    result = client.request("initialize", {"processId": None, "rootUri": uri_of(os.path.dirname(FIXTURE)), "capabilities": {}})["result"]
    caps = result["capabilities"]
    for name in ["definitionProvider", "referencesProvider", "hoverProvider", "documentSymbolProvider", "workspaceSymbolProvider"]:
        check(caps.get(name) is True, f"capability {name}")
    client.notify("initialized", {})

    print("didOpen")
    client.notify("textDocument/didOpen", {"textDocument": {"uri": uri, "languageId": "saad", "version": 1, "text": text}})
    check(client.diagnostics(uri) == [], "no diagnostics for tests/index.sd")

    doc = {"uri": uri}

    print("definition")
    # 'c.grow(by: 1.0)' goes to 'grow :: method'
    m = client.request("textDocument/definition", {"textDocument": doc, "position": position_of(text, 52, "grow")})
    loc = m["result"]
    check(loc and loc["uri"] == uri and loc["range"]["start"] == {"line": 37, "character": 0}, f"definition of grow: {loc}")
    # 'geometry.Origin' is in another file
    m = client.request("textDocument/definition", {"textDocument": doc, "position": position_of(text, 62, "Origin")})
    loc = m["result"]
    check(loc and loc["uri"].endswith("/tests/namespaces/geometry/shapes.sd"), f"definition of geometry.Origin: {loc}")
    # Nothing at a keyword
    m = client.request("textDocument/definition", {"textDocument": doc, "position": position_of(text, 43, "return")})
    check(m["result"] is None, f"no definition for a keyword: {m['result']}")
    # An operator of the program goes to its declaration, like C#: the + of 'c + c' to 'operator + :: (a: Circle, b: Circle)'
    m = client.request("textDocument/definition", {"textDocument": doc, "position": position_of(text, 95, "+")})
    loc = m["result"]
    check(loc and loc["range"]["start"] == {"line": 89, "character": 0}, f"definition of the + of two Circles: {loc}")
    m = client.request("textDocument/references", {"textDocument": doc, "position": position_of(text, 95, "+"), "context": {"includeDeclaration": False}})
    check([r["range"]["start"] for r in m["result"]] == [{"line": 94, "character": 13}], f"the uses of operator +: {m['result']}")
    m = client.request("textDocument/definition", {"textDocument": doc, "position": position_of(text, 91, "+")})
    check(m["result"] is None, f"the + of two f32 is the language's: {m['result']}")

    print("references")
    m = client.request("textDocument/references", {"textDocument": doc, "position": position_of(text, 32, "total"), "context": {"includeDeclaration": True}})
    lines = sorted(r["range"]["start"]["line"] + 1 for r in m["result"])
    check(lines == [32, 57, 65, 66, 69], f"references of total: {lines}")

    print("hover")
    m = client.request("textDocument/hover", {"textDocument": doc, "position": position_of(text, 44, "area")})
    value = m["result"]["contents"]["value"] if m["result"] else ""
    check("area :: method" in value, f"hover of area: {value!r}")
    m = client.request("textDocument/hover", {"textDocument": doc, "position": position_of(text, 53, "Shape")})
    value = m["result"]["contents"]["value"] if m["result"] else ""
    check("Shape :: union" in value and "A shape with a size" in value, f"hover of Shape with its doc: {value!r}")

    print("documentSymbol")
    m = client.request("textDocument/documentSymbol", {"textDocument": doc})
    top = {s["name"]: s for s in m["result"]}
    for name in ["Shape", "Circle", "Status", "Pair", "Count", "Limit", "total", "swapped", "grow", "size", "main"]:
        check(name in top, f"{name} in the outline")
    if "Circle" in top:
        children = [c["name"] for c in top["Circle"]["children"]]
        check(children == ["radius", "area"], f"the children of Circle: {children}")
    check(all(s["kind"] not in (13,) or s["name"] == "total" for s in m["result"]), "no local variables in the outline")

    print("workspace/symbol")
    m = client.request("workspace/symbol", {"query": "swap"})
    names = [s["name"] for s in m["result"]]
    check("swapped" in names, f"workspace symbols for 'swap': {names}")

    print("didChange with an error, and UTF-16 positions")
    broken = text.replace("    n: Count = Limit;", "    n: Count = Limit;\n    letters := \"ø😀\"; x := undefinedName;")
    client.notify("textDocument/didChange", {"textDocument": {"uri": uri, "version": 2}, "contentChanges": [{"text": broken}]})
    diagnostics = client.diagnostics(uri)
    check(len(diagnostics) == 1 and "undefinedName" in diagnostics[0]["message"], f"the error of the unsaved text: {diagnostics}")
    if diagnostics:
        want = position_of(broken, 57, "undefinedName")
        check(diagnostics[0]["range"]["start"] == want, f"UTF-16 position {diagnostics[0]['range']['start']} is {want}")

    print("navigation below an error")
    m = client.request("textDocument/definition", {"textDocument": doc, "position": position_of(broken, 61, "swapped")})
    loc = m["result"]
    check(loc and loc["range"]["start"] == {"line": 33, "character": 0}, f"definition of swapped below the error: {loc}")
    m = client.request("textDocument/hover", {"textDocument": doc, "position": position_of(broken, 71, "drawnName")})
    check(m["result"] is not None, "hover below the error")

    print("completion")
    typing = text.replace("    total += n;", "    total += n;\n    c.\n    c.grow(")
    client.notify("textDocument/didChange", {"textDocument": {"uri": uri, "version": 20}, "contentChanges": [{"text": typing}]})
    m = client.request("textDocument/completion", {"textDocument": doc, "position": {"line": 57, "character": 6}})
    labels = [item["label"] for item in m["result"]]
    check(labels[:3] == ["radius", "area", "grow"], f"the members of c: {labels}")
    m = client.request("textDocument/completion", {"textDocument": doc, "position": {"line": 57, "character": 4}})
    labels = [item["label"] for item in m["result"]]
    check("total" in labels and "swapped" in labels and "fmt" in labels and "for" in labels, f"the names in scope: {labels[:20]}")
    check("q" not in labels, "a variable declared below isn't in scope")

    print("signatureHelp")
    m = client.request("textDocument/signatureHelp", {"textDocument": doc, "position": {"line": 58, "character": 11}})
    result = m["result"]
    check(result and result["signatures"][0]["label"] == "grow(by: f32)" and result["activeParameter"] == 0, f"the signature of grow: {result}")

    print("completion of a value from its context, and of the fields of a struct literal")
    def complete_at(line_text, marker="|"):
        before, after = line_text.split(marker)
        changed = text.replace("    total += n;", "    total += n;\n" + before + after)
        client.notify("textDocument/didChange", {"textDocument": {"uri": uri, "version": 30}, "contentChanges": [{"text": changed}]})
        m = client.request("textDocument/completion", {"textDocument": doc, "position": {"line": 57, "character": len(before)}})
        return m["result"]
    labels = [item["label"] for item in complete_at("    b := status == .|")]
    check(labels == ["open", "closed"], f"the values of Status after '==': {labels}")
    items = complete_at("    s := Status.|")
    labels = [item["label"] for item in items]
    check(labels == ["open", "closed", "count", "names", "values", "from", "type"], f"the values and the members of the enum Status: {labels}")
    detail = {item["label"]: item.get("detail") for item in items}
    check(detail.get("from") == "(number: i64) -> ?Status" and detail.get("values") == "[]Status", f"what the members of Status are: {detail}")
    labels = [item["label"] for item in complete_at("    t := size(.|);")]
    check(labels == ["circle", "square", "empty"], f"the variants of Shape for an argument: {labels}")
    items = complete_at("    p2 := Pair<int>{first: 1, |};")
    check([(i["label"], i.get("insertText")) for i in items] == [("second", "second: ")], f"the field of a struct literal that isn't written: {items}")

    print("signature help while an argument is written")
    def signature_at(line_text, marker="|"):
        before, after = line_text.split(marker)
        changed = text.replace("    total += n;", "    total += n;\n" + before + after)
        client.notify("textDocument/didChange", {"textDocument": {"uri": uri, "version": 31}, "contentChanges": [{"text": changed}]})
        m = client.request("textDocument/signatureHelp", {"textDocument": doc, "position": {"line": 57, "character": len(before)}})
        r = m["result"]
        return (r["signatures"][0]["label"].split("(")[0], r["activeParameter"]) if r else None
    # The signature stays while the argument is a string, a struct literal or an array that is being written, which an
    # editor asks for at each key. A named argument is its parameter, also after a variadic one
    for line_text, wanted in [('    fmt.print("% is |', ("print", 0)), ('    fmt.print("%|", 1);', ("print", 0)),
                              ('    fmt.print("%", Pair<int>{first: 1, |', ("print", 1)), ('    fmt.print("%", [1, 2, |', ("print", 1)),
                              ('    fmt.print("x", 1, 2, newline: |', ("print", 2)), ('    c.grow(by: c.radius * |', ("grow", 0)),
                              ("    if total > 1 {|", None), ("    p4 := Pair<int>{1, |", None)]:
        got = signature_at(line_text)
        check(got == wanted, f"the signature at {line_text!r}: {got}, wanted {wanted}")

    print("methods on slices")
    client.notify("textDocument/didChange", {"textDocument": {"uri": uri, "version": 32}, "contentChanges": [{"text": text}]})
    client.diagnostics_until(uri, lambda d: d == [], tries=40)
    # assert of the prelude, which a statement assert(...) is a call of
    m = client.request("textDocument/definition", {"textDocument": doc, "position": position_of(text, 68, "assert")})
    loc = m["result"]
    check(loc and loc["uri"].endswith("/std/prelude/assert.sd"), f"definition of assert: {loc}")
    m = client.request("textDocument/hover", {"textDocument": doc, "position": position_of(text, 69, "assert")})
    check(m["result"] and "assert ::" in m["result"]["contents"]["value"], f"hover of assert: {m['result']}")
    m = client.request("textDocument/definition", {"textDocument": doc, "position": position_of(text, 100, "filter")})
    loc = m["result"]
    check(loc and loc["uri"].endswith("/std/prelude/collections/interfaces.sd"), f"definition of the filter of a slice, in Iterable: {loc}")
    m = client.request("textDocument/hover", {"textDocument": doc, "position": position_of(text, 100, "filter")})
    check(m["result"] and "filter :: method <T>" in m["result"]["contents"]["value"], f"hover of filter: {m['result']}")
    print("short names of the prelude's types")
    lines = text.split("\n")
    for name, wanted in [("numbers", "numbers: List<int>"), ("ages", "ages: Map<string, int>")]:
        line = next(i for i, l in enumerate(lines) if l.strip().startswith(name + ":") or l.strip().startswith(name + " :"))
        m = client.request("textDocument/hover", {"textDocument": doc, "position": position_of(text, line + 1, name)})
        value = m["result"]["contents"]["value"] if m["result"] else ""
        check(wanted in value and "collections." not in value, f"hover of {name} without the namespace of the prelude: {value!r}")
    labels = [i["label"] for i in complete_at("    nums: [..]int; k := nums.|")]
    check("filter" in labels and "map" in labels and "add" in labels, f"a list has the methods on slices: {labels}")
    labels = [i["label"] for i in complete_at("    nums: [..]int; k := nums.filter(v => v > 1).map(v => v * 2).|")]
    check("count" in labels and "filter" in labels, f"the members of what filter and map give, a List: {labels}")

    # An array literal starts a chain too, e.g [1, 2, 3].map(f)
    labels = [i["label"] for i in complete_at("    k := [1, 2, 3].|")]
    check("map" in labels and "count" in labels, f"the members of an array literal: {labels}")
    labels = [i["label"] for i in complete_at("    k := [1, 2, 3].map(v => v * 2).|")]
    check("add" in labels and "filter" in labels, f"the members of the List that map of an array literal gives: {labels}")
    labels = [i["label"] for i in complete_at('    k := ["a", "b"][0].|')]
    check("len" in labels and "map" not in labels, f"an element of an array literal of strings is a string: {labels}")

    print("completion of named arguments")
    items = complete_at("    c.grow(b|);")
    named = [(i["label"], i.get("insertText")) for i in items if i["kind"] == 6 and i.get("insertText", "").endswith(": ")]
    check(named == [("by", "by: ")], f"the parameter of grow, which names its argument: {named}")
    items = complete_at("    c.grow(by: 1.0, |);")
    check(not any(i.get("insertText") == "by: " for i in items), f"a parameter that is given isn't suggested again: {[i['label'] for i in items][:5]}")
    items = complete_at("    c.grow(by: 1|);")
    check(not any(i.get("insertText") == "by: " for i in items), f"no parameter names for the value of an argument: {[i['label'] for i in items][:5]}")

    print("completion after a literal")
    labels = [i["label"] for i in complete_at('    h := "Hellope".|')]
    check("hash" in labels and "len" in labels, f"the members of a string literal: {labels}")
    labels = [i["label"] for i in complete_at("    h := 42.|")]
    check("hash" in labels, f"the methods of an int literal: {labels}")
    labels = [i["label"] for i in complete_at("    h := 'x'.|")]
    check("isDigit" in labels, f"the methods of a character literal: {labels}")

    print("completion of attributes")
    def complete_at_end(lines, line, character):
        changed = text + "\n" + "\n".join(lines) + "\n"
        client.notify("textDocument/didChange", {"textDocument": {"uri": uri, "version": 31}, "contentChanges": [{"text": changed}]})
        first = changed.count("\n") - len(lines)
        m = client.request("textDocument/completion", {"textDocument": doc, "position": {"line": first + line, "character": character}})
        return [i["label"] for i in m["result"]]
    labels = complete_at_end(["@pr", "later :: () {}"], 0, 3)
    check("private" in labels and "deprecated" in labels and "embed" not in labels, f"the attributes over a function: {labels}")
    labels = complete_at_end(["Later :: struct {", "    @e", "    x: int;", "}"], 1, 6)
    check(labels[:1] == ["embed"] and "private" not in labels, f"the attributes over a member: {labels}")
    print("self in a method of a generic collection")
    stack = ["@implements(Sequence<T>)", "Stack :: struct <T> {", "    items: [..]T;", "    elements :: () -> []T { return self.items.toSlice(); }",
             "    tidy :: * () {", "        self.", "    }", "}"]
    changed = text + "\n" + "\n".join(stack) + "\n"
    client.notify("textDocument/didChange", {"textDocument": {"uri": uri, "version": 33}, "contentChanges": [{"text": changed}]})
    first = changed.count("\n") - len(stack)
    m = client.request("textDocument/completion", {"textDocument": doc, "position": {"line": first + 5, "character": 13}})
    items = {i["label"]: i for i in m["result"]}
    check("items" in items and "elements" in items and "sort" in items, f"self of a generic struct has its members and the methods on slices: {sorted(items)}")
    sort_doc = items.get("sort", {}).get("documentation", {})
    sort_doc = sort_doc.get("value", "") if isinstance(sort_doc, dict) else str(sort_doc)
    check("A method of Sequence" in sort_doc and "A method of Sequence" not in str(items.get("elements", {}).get("documentation", "")), f"the methods on slices say that they come from Sequence: {sort_doc!r}")
    client.notify("textDocument/didChange", {"textDocument": {"uri": uri, "version": 32}, "contentChanges": [{"text": text}]})

    print("completion of calls and of namespaces that aren't imported")
    items = {i["label"]: i for i in complete_at("    c.gr|")}
    grow, area = items.get("grow", {}), items.get("area", {})
    check(grow.get("insertText") == "grow($0)" and grow.get("insertTextFormat") == 2 and "command" in grow, f"a method with parameters gets its parentheses: {grow}")
    check(area.get("insertText") == "area()", f"a method without parameters gets '()': {area}")
    items = {i["label"]: i for i in complete_at("    c.gr|(1.0);")}
    check("insertText" not in items.get("grow", {}), f"no parentheses before a '(': {items.get('grow')}")
    imports_end = next(i for i, l in enumerate(text.split("\n")) if l.startswith("use game.physics;")) + 1
    items = {i["label"]: i for i in complete_at("    t := ti|")}
    edits = items.get("time", {}).get("additionalTextEdits")
    check(edits == [{"range": {"start": {"line": imports_end, "character": 0}, "end": {"line": imports_end, "character": 0}}, "newText": "import time;\n"}],
          f"the namespace time isn't imported, so choosing it imports it: {items.get('time')}")
    items = complete_at("    r := random.|")
    check(items and all(i.get("additionalTextEdits", [{}])[0].get("newText") == "import random;\n" for i in items),
          f"the names of random, which isn't imported, import it: {[(i['label'], i.get('additionalTextEdits')) for i in items][:3]}")

    print("completion in the condition of an #if")
    labels = [item["label"] for item in complete_at("    #if |")]
    check(labels == ["OS", "ARCH", "CHECK_MEMORY", "true", "false"], f"the names of an #if: {labels}")
    labels = [item["label"] for item in complete_at("    #if OS == .|")]
    check(labels == ["windows", "linux"], f"the values of OS: {labels}")
    labels = [item["label"] for item in complete_at("    #if OS == .linux && ARCH != .|")]
    check(labels == ["x64"], f"the values of ARCH: {labels}")

    print("completion of half-written lines, expression trees and inferred struct literals")
    labels = [item["label"] for item in complete_at("    big := [c].filter(x => x.|")]
    check(labels[:2] == ["radius", "area"], f"the members of a lambda's parameter, while the call isn't closed: {labels}")
    labels = [item["label"] for item in complete_at("    k := matching(x => x.radius > 1.0 && x.|")]
    check(labels[:2] == ["radius", "area"], f"the members in an expression tree: {labels}")
    items = complete_at("    cs: []Circle = [{radius: 1.0}, {|")
    check([i["label"] for i in items] == ["radius"], f"the fields of an inferred struct literal: {[i['label'] for i in items]}")
    labels = [item["label"] for item in complete_at("    e := |")]
    check("astInt" not in labels and "Expr" not in labels and "Circle" in labels, f"ast is only offered as ast.Expr, as it is imported: {labels[:40]}")

    print("semanticTokens")
    client.notify("textDocument/didChange", {"textDocument": {"uri": uri, "version": 21}, "contentChanges": [{"text": text}]})
    m = client.request("textDocument/semanticTokens/full", {"textDocument": doc})
    data = m["result"]["data"]
    tokens, line, start = {}, 0, 0
    for k in range(0, len(data), 5):
        dl, ds, length, kind, modifiers = data[k:k + 5]
        start = ds if dl else start + ds
        line += dl
        tokens[(line, start)] = (length, kind, modifiers)
    legend = caps["semanticTokensProvider"]["legend"]["tokenTypes"]
    def token(line, name, nth=0):
        p = position_of(text, line, name, nth)
        t = tokens.get((p["line"], p["character"]))
        return legend[t[1]] if t else None
    check(token(51, "Circle") == "struct", f"Circle is a struct: {token(51, 'Circle')}")
    check(token(51, "radius") == "property", f"radius is a property: {token(51, 'radius')}")
    check(token(52, "grow") == "method", f"grow is a method: {token(52, 'grow')}")
    check(token(60, "swapped") == "function", f"swapped is a function: {token(60, 'swapped')}")
    check(token(54, "open") == "enumMember", f"open is an enum member: {token(54, 'open')}")
    check(token(38, "c") == "parameter", f"c is a parameter: {token(38, 'c')}")
    modifiers = caps["semanticTokensProvider"]["legend"]["tokenModifiers"]
    p = position_of(text, 95, "+")
    t = tokens.get((p["line"], p["character"]))
    check(t and legend[t[1]] == "operator" and t[2] & (1 << modifiers.index("overloaded")), f"the + of two Circles is an overloaded operator: {t}")
    p = position_of(text, 91, "+")
    check(tokens.get((p["line"], p["character"])) is None, f"the + of two f32 is left to the grammar")
    # The diagnostics of the changes above, until the ones of the text as it is again
    client.diagnostics_until(uri, lambda d: d == [], tries=40)

    print("didChange back")
    client.notify("textDocument/didChange", {"textDocument": {"uri": uri, "version": 3}, "contentChanges": [{"text": text}]})
    leftover = client.diagnostics_until(uri, lambda d: d == [], tries=40)
    check(leftover == [], f"the error is cleared: {leftover}")

    print("typing: changes that come one after the other are checked once")
    indexed = sum("Indexed" in line for line in client.log)
    burst = b""
    for version in range(4, 9):
        changed = text.replace("    n: Count = Limit;", f"    n: Count = Limit; typo{version} := oops{version};")
        body = json.dumps({"jsonrpc": "2.0", "method": "textDocument/didChange", "params": {
            "textDocument": {"uri": uri, "version": version}, "contentChanges": [{"text": changed}]}}).encode()
        burst += b"Content-Length: %d\r\n\r\n" % len(body) + body
    client.process.stdin.write(burst)
    client.process.stdin.flush()
    diagnostics = client.diagnostics_until(uri, lambda d: len(d) == 1 and "oops8" in d[0]["message"])
    check(len(diagnostics) == 1 and "oops8" in diagnostics[0]["message"], f"the error of the last change: {diagnostics}")
    m = client.request("textDocument/hover", {"textDocument": doc, "position": position_of(text, 44, "area")})
    runs = sum("Indexed" in line for line in client.log) - indexed
    check(runs <= 2, f"checked {runs} times for 5 changes")  # Once, or twice when a change arrives while the first check runs

    print("hover of self")
    m = client.request("textDocument/hover", {"textDocument": doc, "position": position_of(text, 19, "self")})
    value = m["result"]["contents"]["value"] if m["result"] else ""
    check("self: *Circle" in value, f"hover of the self of a method in a struct: {value!r}")
    m = client.request("textDocument/definition", {"textDocument": doc, "position": position_of(text, 19, "radius")})
    loc = m["result"]
    check(loc and loc["range"]["start"] == {"line": 15, "character": 4}, f"definition of self.radius: {loc}")

    print("rename")
    m = client.request("textDocument/prepareRename", {"textDocument": doc, "position": position_of(text, 51, "radius")})
    check(m.get("result") and m["result"]["placeholder"] == "radius", f"prepareRename of radius: {m}")
    m = client.request("textDocument/rename", {"textDocument": doc, "position": position_of(text, 51, "radius"), "newName": "r"})
    edits = m["result"]["changes"].get(uri, []) if m.get("result") else []
    lines = sorted(e["range"]["start"]["line"] + 1 for e in edits)
    check(lines == [16, 19, 19, 39, 51, 71, 91, 91], f"the edits of renaming radius: {lines}")
    check(all(e["newText"] == "r" for e in edits), "the new name")
    m = client.request("textDocument/rename", {"textDocument": doc, "position": position_of(text, 70, "print"), "newName": "show"})
    check("standard library" in m.get("error", {}).get("message", ""), f"a name of the standard library is renamed there: {m}")
    m = client.request("textDocument/rename", {"textDocument": doc, "position": position_of(text, 60, "swapped"), "newName": "for"})
    check("error" in m, f"a keyword isn't a new name: {m}")

    print("code action: the missing cases of a switch")
    missing = text.replace("        case .closed { total += 2; }\n", "")
    client.notify("textDocument/didChange", {"textDocument": {"uri": uri, "version": 40}, "contentChanges": [{"text": missing}]})
    diagnostics = client.diagnostics_until(uri, lambda d: any("doesn't handle" in x["message"] for x in d))
    m = client.request("textDocument/codeAction", {"textDocument": doc, "range": diagnostics[0]["range"] if diagnostics else {}, "context": {"diagnostics": diagnostics}})
    actions = m.get("result") or []
    new_text = actions[0]["edit"]["changes"][uri][0]["newText"] if actions else ""
    check(new_text == "        case .closed { }\n", f"the case that is added: {new_text!r}")

    print("code action: the missing methods of an @implements")
    implementing = text + "\nLengthy :: interface {\n    length :: () -> int;\n    double :: () -> int { return self.length() * 2; }\n}\n\n@implements(Lengthy)\nRope :: struct {\n    size: int;\n}\n"
    client.notify("textDocument/didChange", {"textDocument": {"uri": uri, "version": 42}, "contentChanges": [{"text": implementing}]})
    diagnostics = client.diagnostics_until(uri, lambda d: any("doesn't implement" in x["message"] for x in d))
    wanted = [x for x in diagnostics if "doesn't implement" in x["message"]]
    m = client.request("textDocument/codeAction", {"textDocument": doc, "range": wanted[0]["range"] if wanted else {}, "context": {"diagnostics": wanted}})
    actions = m.get("result") or []
    new_text = actions[0]["edit"]["changes"][uri][0]["newText"] if actions else ""
    check(new_text == "    length :: () -> int {\n    }\n", f"the method that is added: {new_text!r}")

    print("a broken import keeps the names")
    broken = text.replace("import geometry;", "import geometr;")
    client.notify("textDocument/didChange", {"textDocument": {"uri": uri, "version": 41}, "contentChanges": [{"text": broken}]})
    diagnostics = client.diagnostics_until(uri, lambda d: any("geometr" in x["message"] for x in d))
    check(any("Unknown namespace 'geometr'" in x["message"] for x in diagnostics), f"the error of the import: {[x['message'] for x in diagnostics]}")
    m = client.request("textDocument/hover", {"textDocument": doc, "position": position_of(text, 44, "area")})
    check(m["result"] is not None, "hover while an import is broken")
    m = client.request("textDocument/definition", {"textDocument": doc, "position": position_of(text, 62, "Origin")})
    check(m["result"] and m["result"]["uri"].endswith("/shapes.sd"), f"a name of the broken import still goes to its declaration: {m['result']}")

    print("didSave")
    client.notify("textDocument/didChange", {"textDocument": {"uri": uri, "version": 50}, "contentChanges": [{"text": text}]})
    client.notify("textDocument/didSave", {"textDocument": {"uri": uri}})
    check(client.diagnostics_until(uri, lambda d: d == []) == [], "saved without errors")

    print("a file of the standard library")
    encode = os.path.join(REPO, "std", "encodings", "json", "encode.sd")
    encode_text = open(encode).read()
    encode_uri = uri_of(encode)
    client.notify("textDocument/didOpen", {"textDocument": {"uri": encode_uri, "languageId": "saad", "version": 1, "text": encode_text}})
    check(client.diagnostics_until(encode_uri, lambda d: d == []) == [], "no errors in std/encodings/json/encode.sd")
    encode_line = next(i + 1 for i, line in enumerate(encode_text.split("\n")) if line.startswith("encode ::"))
    m = client.request("textDocument/hover", {"textDocument": {"uri": encode_uri}, "position": position_of(encode_text, encode_line, "encode")})
    value = m["result"]["contents"]["value"] if m["result"] else ""
    check("options := Options{}" in value, f"hover of json.encode shows its default: {value!r}")
    # The attributes of a declaration are shown above its signature, as they are written
    for name, attribute in [("Field", "@attribute"), ("Writer", "@private")]:
        line = next(i + 1 for i, l in enumerate(encode_text.split("\n")) if l.startswith(name + " ::"))
        m = client.request("textDocument/hover", {"textDocument": {"uri": encode_uri}, "position": position_of(encode_text, line, name)})
        value = m["result"]["contents"]["value"] if m["result"] else ""
        check(f"{attribute}\n{name} :: struct" in value, f"hover of {name} shows {attribute}: {value!r}")
    m = client.request("textDocument/documentSymbol", {"textDocument": {"uri": encode_uri}})
    names = [s["name"] for s in m["result"] or []]
    check("Writer" in names and "writeAny" in names, f"the outline of encode.sd: {names[:12]}")

    print("a change to the program doesn't index the standard library again")
    std_runs = lambda: sum("Indexed" in line and "/std/encodings/json/encode.sd" in line for line in client.log)
    before = std_runs()
    edited = text.replace("    n: Count = Limit;", "    n: Count = Limit; extra := 1;")
    client.notify("textDocument/didChange", {"textDocument": {"uri": uri, "version": 60}, "contentChanges": [{"text": edited}]})
    m = client.request("textDocument/hover", {"textDocument": doc, "position": position_of(text, 44, "area")})
    check(m["result"] is not None, "hover in the program after it changed")
    m = client.request("textDocument/hover", {"textDocument": {"uri": encode_uri}, "position": position_of(encode_text, encode_line, "encode")})
    check(m["result"] is not None, "hover in the standard library after the program changed")
    check(std_runs() == before, f"the standard library was indexed {std_runs() - before} more times for a change to the program")
    client.notify("textDocument/didChange", {"textDocument": {"uri": uri, "version": 61}, "contentChanges": [{"text": text}]})
    client.notify("textDocument/didClose", {"textDocument": {"uri": encode_uri}})

    print("a generic that nothing instantiates")
    # The methods of dbms.KeyedTable are only checked for its instances, and the standard library has none. The index
    # checks them with stand-in types, so their names go to their declarations
    table = os.path.join(REPO, "std", "dbms", "table.sd")
    table_text = open(table).read()
    table_uri = uri_of(table)
    client.notify("textDocument/didOpen", {"textDocument": {"uri": table_uri, "languageId": "saad", "version": 1, "text": table_text}})
    check(client.diagnostics_until(table_uri, lambda d: d == []) == [], "no errors in std/dbms/table.sd")
    lines = table_text.split("\n")
    keyed = next(i for i, line in enumerate(lines) if line.startswith("KeyedTable ::"))
    get_line = next(i + 1 for i, line in enumerate(lines) if i > keyed and "conn.queryOne<T>" in line)
    m = client.request("textDocument/definition", {"textDocument": {"uri": table_uri}, "position": position_of(table_text, get_line, "queryOne")})
    check(m["result"] and m["result"]["uri"].endswith("/dbms/dbms.sd"), f"queryOne in KeyedTable.get goes to dbms.sd: {m['result']}")
    m = client.request("textDocument/hover", {"textDocument": {"uri": table_uri}, "position": position_of(table_text, get_line + 5, "stored")})
    value = m["result"]["contents"]["value"] if m["result"] else ""
    check("*T" in value, f"hover of a variable of type *T in KeyedTable.get: {value!r}")
    client.notify("textDocument/didClose", {"textDocument": {"uri": table_uri}})

    print("completion in the value of an attribute")
    attr_path = os.path.join(tempfile.mkdtemp(), "attributes.sd")
    attr_text = "import cli;\n\n@cli.Options(ab)\nOptions :: struct {\n    @cli.Arg(help: \"x\", )\n    bots := 4;\n    @cli.Arg(naming: .)\n    games := 3;\n}\n\nmain :: () {}\n"
    open(attr_path, "w").write(attr_text)
    attr_uri = uri_of(attr_path)
    client.notify("textDocument/didOpen", {"textDocument": {"uri": attr_uri, "languageId": "saad", "version": 1, "text": attr_text}})
    m = client.request("textDocument/completion", {"textDocument": {"uri": attr_uri}, "position": {"line": 2, "character": 15}})
    labels = [item["label"] for item in m["result"] or []]
    check(labels == ["name", "about", "naming"], f"the fields of @cli.Options: {labels}")
    m = client.request("textDocument/completion", {"textDocument": {"uri": attr_uri}, "position": {"line": 4, "character": 23}})
    labels = [item["label"] for item in m["result"] or []]
    check("short" in labels and "required" in labels and "help" not in labels, f"the fields of @cli.Arg that aren't written: {labels}")
    m = client.request("textDocument/completion", {"textDocument": {"uri": attr_uri}, "position": {"line": 6, "character": 22}})
    labels = [item["label"] for item in m["result"] or []]
    check(labels == ["camel", "kebab", "snake"], f"the values of the optional enum naming: {labels}")
    client.notify("textDocument/didClose", {"textDocument": {"uri": attr_uri}})

    print("an import that is added has a blank line before the code")
    for before, line, new_text in [("", 0, "import fmt;\n\n"), ("import os;\n", 1, "import fmt;\n\n"), ("import os;\n\n", 1, "import fmt;\n")]:
        added_path = os.path.join(tempfile.mkdtemp(), "added.sd")
        added_text = before + "main :: () {\n    fmt.pri\n}\n"
        open(added_path, "w").write(added_text)
        added_uri = uri_of(added_path)
        client.notify("textDocument/didOpen", {"textDocument": {"uri": added_uri, "languageId": "saad", "version": 1, "text": added_text}})
        m = client.request("textDocument/completion", {"textDocument": {"uri": added_uri}, "position": {"line": before.count("\n") + 1, "character": 11}})
        edits = next((i.get("additionalTextEdits") for i in m["result"] or [] if i["label"] == "print"), None)
        check(edits == [{"range": {"start": {"line": line, "character": 0}, "end": {"line": line, "character": 0}}, "newText": new_text}], f"the import of fmt after {before!r}: {edits}")
        client.notify("textDocument/didClose", {"textDocument": {"uri": added_uri}})

    print("formatting")
    check(caps.get("documentFormattingProvider") is True, "capability documentFormattingProvider")
    fmt_path = os.path.join(tempfile.mkdtemp(), "messy.sd")
    messy = "main :: () {\n    x:=1;\n    y := 2;\n  if x>0 { y = 3; }\n}\n"
    open(fmt_path, "w").write(messy)
    fmt_uri = uri_of(fmt_path)
    client.notify("textDocument/didOpen", {"textDocument": {"uri": fmt_uri, "languageId": "saad", "version": 1, "text": messy}})
    m = client.request("textDocument/formatting", {"textDocument": {"uri": fmt_uri}, "options": {"tabSize": 4, "insertSpaces": True}})
    edits = m.get("result") or []
    lines = messy.split("\n")
    formatted = messy
    if len(edits) == 1:
        start, end = edits[0]["range"]["start"]["line"], edits[0]["range"]["end"]["line"]
        formatted = "".join(l + "\n" for l in lines[:start]) + edits[0]["newText"] + "\n".join(lines[end:])
    check(formatted == "main :: () {\n    x := 1;\n    y := 2;\n    if x > 0 { y = 3; }\n}\n", f"the formatted text: {formatted!r}")
    check(len(edits) == 1 and edits[0]["range"]["start"]["line"] == 1 and edits[0]["range"]["end"]["line"] == 4, f"only the lines that change are replaced: {edits}")
    client.notify("textDocument/didChange", {"textDocument": {"uri": fmt_uri, "version": 2}, "contentChanges": [{"text": formatted}]})
    m = client.request("textDocument/formatting", {"textDocument": {"uri": fmt_uri}, "options": {}})
    check(m.get("result") == [], f"a formatted text needs no edits: {m}")
    client.notify("textDocument/didClose", {"textDocument": {"uri": fmt_uri}})

    print("kind enums and narrowing")
    kinds = os.path.join(REPO, "tests", "kind_narrowing.sd")
    kinds_text = open(kinds).read()
    kinds_doc = {"uri": uri_of(kinds)}
    client.notify("textDocument/didOpen", {"textDocument": {"uri": kinds_doc["uri"], "languageId": "saad", "version": 1, "text": kinds_text}})
    check(client.diagnostics_until(kinds_doc["uri"], lambda d: d == []) == [], "no errors in tests/kind_narrowing.sd")
    def kinds_hover(line, needle, nth=0):
        m = client.request("textDocument/hover", {"textDocument": kinds_doc, "position": position_of(kinds_text, line, needle, nth)})
        return m["result"]["contents"]["value"] if m["result"] else ""
    value = kinds_hover(34, "n.value")
    check("n: *Num" in value and "narrowed" in value, f"hover of n after n.kind == .num: {value!r}")
    value = kinds_hover(37, "n.left")
    check("n: *Add" in value, f"hover of n in case .add: {value!r}")
    value = kinds_hover(38, "n.line")
    check("n: *Expr" in value, f"hover of n in case .expr, a group: {value!r}")
    value = kinds_hover(46, "n.line")
    check("n: *Expr" in value, f"hover of n after 'if n.kind != .expr {{ return 0; }}': {value!r}")
    value = kinds_hover(33, "n")
    check("n: *Node" in value and "narrowed" not in value, f"hover of n where it isn't narrowed: {value!r}")
    value = kinds_hover(33, "num")
    check("NodeKind.num: Num = 0" in value, f"hover of .num: {value!r}")
    value = kinds_hover(39, "stmt")
    check("NodeKind.stmt = 2" in value, f"hover of .stmt: {value!r}")
    value = kinds_hover(9, "expr")
    check("NodeKind.expr: Expr { num, add }" in value and "group" in value, f"hover of the group expr: {value!r}")
    def kinds_complete(old, new, line, character):
        changed = kinds_text.replace(old, new)
        client.notify("textDocument/didChange", {"textDocument": {"uri": kinds_doc["uri"], "version": 2}, "contentChanges": [{"text": changed}]})
        m = client.request("textDocument/completion", {"textDocument": kinds_doc, "position": {"line": line - 1, "character": character}})
        return [item["label"] for item in m["result"]]
    labels = kinds_complete("        return n.value;", "        return n.", 34, 17)
    check("value" in labels and "line" in labels and "kind" in labels, f"the members of n after n.kind == .num: {labels}")
    labels = kinds_complete("        case .add { return n.left + n.right; }", "        case .add { return n. }", 37, 29)
    check("left" in labels and "right" in labels, f"the members of n in case .add: {labels}")
    labels = kinds_complete("        case .stmt { return 0; }", "        case . { return 0; }", 39, 14)
    check(labels[:4] == ["num", "add", "stmt", "expr"], f"the values and the groups after case .: {labels}")
    labels = kinds_complete("    num.kind = .num;", "    num.kind = .;", 51, 16)
    check("num" in labels and "expr" not in labels, f"a group isn't a value to give: {labels}")
    client.notify("textDocument/didChange", {"textDocument": {"uri": kinds_doc["uri"], "version": 3}, "contentChanges": [{"text": kinds_text}]})
    check(client.diagnostics_until(kinds_doc["uri"], lambda d: d == []) == [], "tests/kind_narrowing.sd as it was")

    print("documentHighlight, typeDefinition, inlayHint and foldingRange")
    m = client.request("textDocument/documentHighlight", {"textDocument": kinds_doc, "position": position_of(kinds_text, 34, "n.value")})
    lines = sorted((h["range"]["start"]["line"] + 1, h["kind"]) for h in m["result"])
    check((32, 3) in lines and (34, 2) in lines and (46, 2) not in lines, f"the uses of n in evaluate: {lines}")
    def type_definition(line, needle):
        m = client.request("textDocument/typeDefinition", {"textDocument": kinds_doc, "position": position_of(kinds_text, line, needle)})
        return m["result"]["range"]["start"]["line"] + 1 if m["result"] else None
    check(type_definition(34, "n.value") == 21, "the type of n after n.kind == .num is Num")
    check(type_definition(33, "n.kind") == 4, "the type of n is Node")
    check(type_definition(10, "num") == 21, "the type of .num is its subtype Num")
    check(type_definition(32, "evaluate") is None, "evaluate gives an int, which has no declaration")
    m = client.request("textDocument/inlayHint", {"textDocument": kinds_doc, "range": {"start": {"line": 0, "character": 0}, "end": {"line": 80, "character": 0}}})
    hints = {(h["position"]["line"] + 1, h["label"]) for h in m["result"]}
    lines = kinds_text.split("\n")
    doubled = next(i + 1 for i, l in enumerate(lines) if "doubled :=" in l)
    check((doubled, ": int") in hints, f"the type of doubled: {sorted(hints)}")
    check((doubled + 3, ": int") in hints and (doubled + 3, ": List<int>") in hints, f"the types of big and of the parameter v of the lambda: {sorted(hints)}")
    check(not any(label == ": Num" for _, label in hints), f"no hint for num := Num{{}}: {sorted(hints)}")
    m = client.request("textDocument/foldingRange", {"textDocument": kinds_doc})
    folds = {(f["startLine"] + 1, f["endLine"] + 1) for f in m["result"]}
    check((32, 41) in folds and (8, 13) in folds, f"the folds of evaluate and NodeKind: {sorted(folds)}")
    client.notify("textDocument/didClose", {"textDocument": kinds_doc})

    print("unknown request")
    m = client.request("textDocument/linkedEditingRange", {"textDocument": doc, "position": {"line": 0, "character": 0}})
    check(m.get("error", {}).get("code") == -32601, f"an unknown request is an error: {m}")

    print("shutdown")
    m = client.request("shutdown", None)
    check("result" in m and m["result"] is None, "shutdown")
    client.notify("exit", None)
    code = client.process.wait(timeout=10)
    check(code == 0, f"exit code {code}")

    if failures:
        print("\nThe log of the server:\n" + "\n".join(client.log))
        print(f"\n{len(failures)} checks failed")
        sys.exit(1)
    print("\nAll checks passed")

if __name__ == "__main__":
    main()
