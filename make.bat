@echo off
setlocal

:: Builds bin\saad.exe
::
::   make.bat           without the LLVM backend: quick to build, and 'saad build --llvm' says the compiler has no LLVM
::   make.bat --llvm    with the LLVM backend (saad build --llvm), from a MinGW build of LLVM whose llvm-config is on the
::                      PATH, e.g of MSYS2: 'pacman -S mingw-w64-x86_64-llvm mingw-w64-x86_64-gcc', with
::                      C:\msys64\mingw64\bin first on the PATH. LLVM is linked into saad.exe (its static libraries, only
::                      the parts for x64), so saad.exe needs no LLVM to run
::
:: Set SAAD_DEBUG=1 to build without optimizations, for debugging the compiler

set WITH_LLVM=0
:arguments
if "%~1"=="" goto arguments_done
if /i "%~1"=="--llvm" (
    set WITH_LLVM=1
) else (
    echo Unknown argument '%~1'. Use: make.bat [--llvm]
    exit /b 1
)
shift
goto arguments
:arguments_done

:: Compiler flags: optimized, with debug information
set OPTIMIZE=-O2
if "%SAAD_DEBUG%"=="1" set OPTIMIZE=-O0
set CFLAGS=-Wall -Wextra -pedantic -ggdb %OPTIMIZE%

if not exist build mkdir build
if not exist bin mkdir bin

:: The files compiled on their own. main.c includes the rest
set FILES=ast lexer parser scope
for %%f in (%FILES%) do (
    gcc %CFLAGS% -c src/%%f.c -o build/%%f.o
    if errorlevel 1 exit /b 1
)

if "%WITH_LLVM%"=="1" goto with_llvm

gcc %CFLAGS% -o ./bin/saad.exe build/ast.o build/lexer.o build/parser.o build/scope.o src/main.c
if errorlevel 1 exit /b 1
echo Built ./bin/saad.exe
exit /b 0

:with_llvm
where llvm-config >nul 2>nul
if errorlevel 1 (
    echo error: --llvm needs llvm-config of a MinGW build of LLVM on the PATH, e.g of MSYS2:
    echo     pacman -S mingw-w64-x86_64-llvm mingw-w64-x86_64-gcc
    echo and then C:\msys64\mingw64\bin first on the PATH
    exit /b 1
)
for /f "delims=" %%i in ('llvm-config --includedir') do set LLVM_INCLUDE=%%i
for /f "delims=" %%i in ('llvm-config --libdir') do set LLVM_LIBDIR=%%i
for /f "delims=" %%i in ('llvm-config --link-static --libs x86codegen x86asmparser passes') do set LLVM_LIBS=%%i
for /f "delims=" %%i in ('llvm-config --link-static --system-libs') do set LLVM_SYSTEM_LIBS=%%i
if not exist "%LLVM_INCLUDE%\llvm-c\Core.h" (
    echo error: The C headers of LLVM aren't in %LLVM_INCLUDE%\llvm-c
    exit /b 1
)

gcc %CFLAGS% -DSAAD_LLVM -isystem "%LLVM_INCLUDE%" -c src/main.c -o build/main.o
if errorlevel 1 exit /b 1
g++ -o ./bin/saad.exe build/ast.o build/lexer.o build/parser.o build/scope.o build/main.o ^
    -L"%LLVM_LIBDIR%" %LLVM_LIBS% %LLVM_SYSTEM_LIBS% -static
if errorlevel 1 exit /b 1
echo Built ./bin/saad.exe (with LLVM)
exit /b 0
