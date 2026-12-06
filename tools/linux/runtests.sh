#!/usr/bin/env bash
# Runs every test on Linux: tests/*.sd and the lessons examples/[0-9]*.sd must compile and run with exit code 0,
# tests/check_memory/*.sd too when they are built with --check-memory, and tests/should_fail/*.sd must be rejected by
# the compiler.
#
#   tools/linux/runtests.sh            with the x64 backend
#   tools/linux/runtests.sh --llvm     with the LLVM backend, also for the language server
#
# With SAAD_CODELLDB set to an unpacked CodeLLDB, it also debugs a program like the VS Code extension does.
#
# Requirements: gcc, and LLVM (e.g llvm-18-dev) for --llvm. Builds the compiler with ./build.sh first.

HERE="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
cd "$REPO"

export SAAD_BUILD_FLAGS=""
[ "$1" = "--llvm" ] && export SAAD_BUILD_FLAGS="--llvm"

bash ./build.sh > /dev/null || exit 1

RED=$'\e[31m'; GREEN=$'\e[32m'; RESET=$'\e[0m'
passed=0; failed=0

for f in tests/*.sd tests/std/*.sd tests/backend/*.sd examples/[0-9]*.sd; do
    printf "%-56s " "$f"
    if ! output=$(./bin/saad build "$f" --elf $SAAD_BUILD_FLAGS 2>&1); then
        echo "${RED}COMPILE ERROR${RESET}"
        echo "$output" | grep -iE 'error' | head -3 | sed 's/^/    /'
        failed=$((failed + 1))
        continue
    fi
    if output=$(bash "$HERE/run.sh" "$(dirname "$f")/build/out.o" 2>&1); then
        echo "${GREEN}OK${RESET}"
        passed=$((passed + 1))
    else
        echo "${RED}RUN FAILED${RESET}"
        echo "$output" | tail -3 | sed 's/^/    /'
        failed=$((failed + 1))
    fi
done

# tests/check_memory: built with --check-memory, which finds uses of the memory of arenas that were cleared or freed
for f in tests/check_memory/*.sd; do
    printf "%-56s " "$f"
    if ! output=$(./bin/saad build "$f" --elf --check-memory $SAAD_BUILD_FLAGS 2>&1); then
        echo "${RED}COMPILE ERROR${RESET}"
        echo "$output" | grep -iE 'error' | head -3 | sed 's/^/    /'
        failed=$((failed + 1))
        continue
    fi
    if output=$(bash "$HERE/run.sh" "$(dirname "$f")/build/out.o" 2>&1); then
        echo "${GREEN}OK${RESET}"
        passed=$((passed + 1))
    else
        echo "${RED}RUN FAILED${RESET}"
        echo "$output" | tail -3 | sed 's/^/    /'
        failed=$((failed + 1))
    fi
done

# A should_fail test can require the error output to contain some text with lines like:
#   // expect-error: Conflicting types for type parameter 'T'
# A test with a line '// check-only' is an error that only 'saad check' finds, e.g of a file of the project that a build
# doesn't read
for f in tests/should_fail/*.sd; do
    printf "%-56s " "$f"
    command="build"
    grep -q '^// check-only' "$f" && command="check"
    output=$(./bin/saad $command "$f" 2>&1)
    code=$?
    output=$(printf '%s' "$output" | sed 's/\x1b\[[0-9;]*m//g') # Without colors
    missing=""
    while IFS= read -r expected; do
        if ! printf '%s' "$output" | grep -qF -- "$expected"; then
            missing="$expected"
            break
        fi
    done < <(sed -n 's|^[[:space:]]*// expect-error: ||p' "$f")
    # A crash (signal) is not the same as rejecting the program
    if [ $code -eq 0 ] || [ $code -ge 128 -a $code -ne 255 ]; then
        echo "${RED}FAILED (exit code $code)${RESET}"
        failed=$((failed + 1))
    elif [ -n "$missing" ]; then
        echo "${RED}FAILED (wrong error)${RESET}"
        echo "    expected the error to contain: $missing"
        echo "$output" | grep -E 'error' | head -3 | sed 's/^/    /'
        failed=$((failed + 1))
    elif ! ./bin/saad check "$f" --json | grep -q '"success": false, "diagnostics": \[$'; then
        # 'saad check --json' must report it too, as an editor reads that
        echo "${RED}FAILED (saad check --json didn't report it)${RESET}"
        failed=$((failed + 1))
    else
        echo "${GREEN}OK (rejected)${RESET}"
        passed=$((passed + 1))
    fi
done

# 'saad index' must know every name of tests/index.sd (needs python3)
if command -v python3 > /dev/null; then
    printf "%-56s " "saad index tests/index.sd"
    if output=$(./bin/saad index tests/index.sd | python3 "$HERE/check_index.py" tests/index.sd 2>&1); then
        echo "${GREEN}OK${RESET}"
        passed=$((passed + 1))
    else
        echo "${RED}FAILED${RESET}"
        echo "$output" | head -5 | sed 's/^/    /'
        failed=$((failed + 1))
    fi

    # A file of the prelude as the main file, as an editor checks the file it opens. The prelude files import each other
    printf "%-56s " "the files of std/prelude as the main file"
    prelude_failed=""
    for f in std/prelude/*.sd; do
        ./bin/saad check "$f" > /dev/null 2>&1 || prelude_failed="$prelude_failed $f"
    done
    if ! ./bin/saad index std/prelude/collections/list.sd --all-std 2>/dev/null | python3 -c "import json,sys; d=json.load(sys.stdin); sys.exit(any(x['severity'] == 1 for x in d['diagnostics']))"; then
        prelude_failed="$prelude_failed (index --all-std of collections/list.sd)"
    fi
    if [ -z "$prelude_failed" ]; then
        echo "${GREEN}OK${RESET}"
        passed=$((passed + 1))
    else
        echo "${RED}FAILED${RESET}"
        echo "    $prelude_failed"
        failed=$((failed + 1))
    fi

    # The warnings of tests/warnings/*.sd: each line with 'warn: <text>' gets a warning with the text, and no other line does
    printf "%-56s " "warnings (tests/warnings)"
    warnings_failed=""
    for f in tests/warnings/*.sd; do
        output=$(./bin/saad check "$f" 2>&1 | sed 's/\x1b\[[0-9;]*m//g')
        got=$(echo "$output" | grep -oE '^[^ ]+:[0-9]+:[0-9]+ warning: .*' | sed -E 's/^[^:]+:([0-9]+):[0-9]+ warning: (.*)$/\1|\2/' | sort)
        while IFS= read -r line; do
            n=${line%%:*}; text=${line#*warn: }
            echo "$got" | grep -q "^$n|$text" || warnings_failed="$warnings_failed $f:$n"
        done < <(grep -n "// warn: " "$f" | sed -E 's/^([0-9]+):.*\/\/ warn: (.*)$/\1:warn: \2/')
        expected=$(grep -c "// warn: " "$f")
        count=$(echo "$got" | grep -c '|' )
        [ "$count" = "$expected" ] || warnings_failed="$warnings_failed $f(got $count warnings, wanted $expected)"
    done
    if [ -z "$warnings_failed" ]; then
        echo "${GREEN}OK${RESET}"
        passed=$((passed + 1))
    else
        echo "${RED}FAILED${RESET}"
        echo "    $warnings_failed"
        failed=$((failed + 1))
    fi

    # saad fmt: tests/format/*.input formats into its .formatted, which stays as it is, and formatting all the code twice
    # gives what formatting it once gives
    printf "%-56s " "saad fmt (tests/format, and the code is formatted)"
    fmt_failed=""
    for input in tests/format/*.input; do
        expected="${input%.input}.formatted"
        if ! ./bin/saad fmt --stdout "$input" 2>&1 | cmp -s - "$expected"; then fmt_failed="$input isn't formatted into $expected"; break; fi
        if ! ./bin/saad fmt --stdout "$expected" 2>&1 | cmp -s - "$expected"; then fmt_failed="$expected changes when it is formatted"; break; fi
    done
    if [ -z "$fmt_failed" ]; then
        FMT_TMP="$(mktemp -d)"
        for f in $(find std tests examples lsp -name '*.sd' -not -path '*/build/*'); do
            if ./bin/saad fmt --stdout "$f" > "$FMT_TMP/once.sd" 2>/dev/null; then
                ./bin/saad fmt --stdout "$FMT_TMP/once.sd" > "$FMT_TMP/twice.sd" 2>/dev/null
                if ! cmp -s "$FMT_TMP/once.sd" "$FMT_TMP/twice.sd"; then fmt_failed="formatting $f again changes it"; break; fi
            fi
        done
        rm -rf "$FMT_TMP"
    fi
    if [ -z "$fmt_failed" ] && ./bin/saad fmt --stdout tests/should_fail/unterminated_string.sd > /dev/null 2>&1; then
        fmt_failed="a file that doesn't lex was formatted"
    fi
    # The code of the repository is formatted (tests/should_fail has files that don't lex on purpose)
    if [ -z "$fmt_failed" ]; then
        unformatted=$(./bin/saad fmt --check std examples lsp tools tests/std tests/backend tests/db tests/*.sd 2>&1)
        [ $? -eq 0 ] || fmt_failed="not formatted (saad fmt <file> formats it): $(echo "$unformatted" | head -3 | tr '\n' ' ')"
    fi
    if [ -z "$fmt_failed" ]; then
        echo "${GREEN}OK${RESET}"
        passed=$((passed + 1))
    else
        echo "${RED}FAILED${RESET}"
        echo "    $fmt_failed"
        failed=$((failed + 1))
    fi

    # After a mistake, the compiler reports it and goes on, so the index has the rest of the program
    printf "%-56s " "error recovery (check_recovery.py)"
    if output=$(python3 "$HERE/check_recovery.py" 2>&1); then
        echo "${GREEN}OK${RESET}"
        passed=$((passed + 1))
    else
        echo "${RED}FAILED${RESET}"
        echo "$output" | grep -A3 FAILED | head -10 | sed 's/^/    /'
        failed=$((failed + 1))
    fi

    # Broken programs don't crash the compiler (a fixed seed, so the run is the same each time)
    printf "%-56s " "error recovery (fuzz_recovery.py 150 cases)"
    if output=$(timeout 300 python3 "$HERE/fuzz_recovery.py" 150 1 2>&1); then
        echo "${GREEN}OK${RESET}"
        passed=$((passed + 1))
    else
        echo "${RED}FAILED${RESET}"
        echo "$output" | tail -5 | sed 's/^/    /'
        failed=$((failed + 1))
    fi

    # The language server (lsp/), talked to like an editor does
    printf "%-56s " "language server lsp/"
    if output=$(bash "$HERE/build_lsp.sh" 2>&1 > /dev/null && timeout 120 python3 "$HERE/check_lsp.py" "$REPO/build/linux/saad-lsp" 2>&1); then
        echo "${GREEN}OK${RESET}"
        passed=$((passed + 1))
    else
        echo "${RED}FAILED${RESET}"
        echo "$output" | grep -v '^[a-zA-Z/]*$' | head -10 | sed 's/^/    /'
        failed=$((failed + 1))
    fi
fi

# https (TLS with OpenSSL) against a local openssl s_server (needs openssl and libssl-dev)
if command -v openssl > /dev/null && [ -f /usr/include/openssl/ssl.h ]; then
    printf "%-56s " "https (check_tls.sh)"
    if output=$(bash "$HERE/check_tls.sh" 2>&1); then
        echo "${GREEN}OK${RESET}"
        passed=$((passed + 1))
    else
        echo "${RED}FAILED${RESET}"
        echo "$output" | head -6 | sed 's/^/    /'
        failed=$((failed + 1))
    fi
fi

# raymath (std/vendor/raymath.sd) and the operators of raylib.sd, with raymath.h compiled for Linux (needs objcopy and ld)
if command -v objcopy > /dev/null && command -v ld > /dev/null; then
    printf "%-56s " "raymath (check_raymath.sh $SAAD_BUILD_FLAGS)"
    if output=$(bash "$HERE/check_raymath.sh" $SAAD_BUILD_FLAGS 2>&1); then
        echo "${GREEN}OK${RESET}"
        passed=$((passed + 1))
    else
        echo "${RED}FAILED${RESET}"
        echo "$output" | tail -5 | sed 's/^/    /'
        failed=$((failed + 1))
    fi
fi

# The compiler builds for Windows like make.bat does, without errors or warnings, when MinGW is installed
# (apt install gcc-mingw-w64-x86-64). Only compiled, not run
if command -v x86_64-w64-mingw32-gcc > /dev/null; then
    printf "%-56s " "windows build (x86_64-w64-mingw32-gcc, like make.bat)"
    windir=$(mktemp -d)
    if output=$( (cd "$REPO" && for f in ast lexer parser scope; do x86_64-w64-mingw32-gcc -Wall -Wextra -pedantic -O0 -c src/$f.c -o "$windir/$f.o" || exit 1; done &&
                x86_64-w64-mingw32-gcc -Wall -Wextra -pedantic -O0 -o "$windir/saad.exe" "$windir"/ast.o "$windir"/lexer.o "$windir"/parser.o "$windir"/scope.o src/main.c) 2>&1) &&
       ! echo "$output" | grep -q "warning\|error"; then
        echo "${GREEN}OK${RESET}"
        passed=$((passed + 1))
    else
        echo "${RED}FAILED${RESET}"
        echo "$output" | grep "warning\|error" | head -5 | sed 's/^/    /'
        failed=$((failed + 1))
    fi
    rm -rf "$windir"
fi

# Debugging like the VS Code extension does, with CodeLLDB, when SAAD_CODELLDB is the folder of an unpacked CodeLLDB
# (the 'extension' folder of codelldb-linux-x64.vsix) and node is installed
if [ -n "$SAAD_CODELLDB" ] && command -v node > /dev/null; then
    for backend in "" "--llvm"; do
        if [ -n "$backend" ] && ! ./bin/saad build tests/debug/variables.sd --elf --llvm > /dev/null 2>&1; then continue; fi
        printf "%-56s " "VS Code debugging (check_vscode_debug.js $backend)"
        if output=$(timeout 180 node "$HERE/check_vscode_debug.js" "$SAAD_CODELLDB" $backend 2>&1); then
            echo "${GREEN}OK${RESET}"
            passed=$((passed + 1))
        else
            echo "${RED}FAILED${RESET}"
            echo "$output" | grep "FAILED" | head -5 | sed 's/^/    /'
            failed=$((failed + 1))
        fi
    done
fi

# The debug information of both backends, in LLDB (needs lldb, and a saad built with LLVM for the LLVM backend)
if command -v lldb > /dev/null; then
    for backend in "" "--llvm"; do
        if [ -n "$backend" ] && ! ./bin/saad build tests/debug/variables.sd --elf --llvm > /dev/null 2>&1; then continue; fi
        printf "%-56s " "debug information (check_debug.sh $backend)"
        if output=$(bash "$HERE/check_debug.sh" $backend 2>&1); then
            echo "${GREEN}OK${RESET}"
            passed=$((passed + 1))
        else
            echo "${RED}FAILED${RESET}"
            echo "$output" | grep "missing" | head -5 | sed 's/^/    /'
            failed=$((failed + 1))
        fi
    done
fi

echo
echo "$passed passed, $failed failed"
[ $failed -eq 0 ]
