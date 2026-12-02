# Runs the tests on Windows: builds the compiler (make.bat) and the test runner (tests/_test_runner.c), and runs every
# test, on as many threads as the computer has cores. The results come in the order of the tests, and at the end how it
# went and how long it took.
#
#   .\runtests.ps1                    every test
#   .\runtests.ps1 --threads 16       on 16 threads
#   .\runtests.ps1 cli                only the tests whose path has 'cli' in it
#   .\runtests.ps1 --llvm             with the compiler built with LLVM (make.bat --llvm)
#
# Every test is built and run as a process of its own, so the tests don't change each other. tools/linux/runtests.sh
# runs them on Linux.

$ErrorActionPreference = "Stop"
Set-Location $PSScriptRoot

# --llvm is for make.bat, the rest for the runner
$makeArgs = @()
$runnerArgs = @()
foreach ($arg in $args) {
    if ($arg -eq "--llvm") { $makeArgs += "--llvm" } else { $runnerArgs += "$arg" }
}

& cmd /c make.bat @makeArgs
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

if (-not (Test-Path "build")) {
    New-Item -ItemType Directory -Path "build" | Out-Null
}
gcc -O2 -Wall -Wextra -o "build/run_tests.exe" "tests/_test_runner.c"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

& "build/run_tests.exe" @runnerArgs
exit $LASTEXITCODE
