# Runs the tests on Windows with the compiler that make.bat built (bin\saad.exe), on as many threads as the computer
# has cores. Run make.bat first after changing the compiler. The results come in the order of the tests, and at the end
# why the failed ones failed, and how long it took.
#
#   .\runtests.ps1                    every test
#   .\runtests.ps1 --threads 16       on 16 threads
#   .\runtests.ps1 cli                only the tests whose path has 'cli' in it
#
# Every test is built and run as a process of its own, so the tests don't change each other. tools/linux/runtests.sh
# runs them on Linux.

$ErrorActionPreference = "Stop"
Set-Location $PSScriptRoot

if (-not (Test-Path "bin/saad.exe")) {
    Write-Host "bin\saad.exe isn't there. Build the compiler first with make.bat"
    exit 1
}
if (-not (Test-Path "build")) {
    New-Item -ItemType Directory -Path "build" | Out-Null
}
gcc -O2 -Wall -Wextra -o "build/run_tests.exe" "tests/_test_runner.c"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

& "build/run_tests.exe" @args
exit $LASTEXITCODE
