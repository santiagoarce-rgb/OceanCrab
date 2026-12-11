# check.ps1 <installed folder>: do the launcher and its compiler work on this Windows?
param([string]$App)
$ErrorActionPreference = 'Stop'

function Assert($ok, $what) { if (-not $ok) { throw $what }; Write-Host "ok: $what" }

# The stand-in has an accent in its path, as a user name may.
$work = Join-Path $env:TEMP 'oceancrab-ñ'
New-Item -ItemType Directory -Force $work | Out-Null
$env:OCEANCRAB_DATA = $work
$p = Start-Process -Wait -PassThru "$App\OceanCrab.exe" '--help'
Assert ($p.ExitCode -eq 0) "the launcher starts (exit $($p.ExitCode))"
$p = Start-Process -Wait -PassThru "$App\engine\psp_recomp.exe"
Assert ($p.ExitCode -in 0, 1, 2) "the translator starts (exit $($p.ExitCode))"

@'
#include "psprecomp/runtime.hpp"
#include "psprecomp/guest_memory.hpp"
#include <cmath>
namespace psprecomp {
void stand_in(Runtime &rt, AllegrexContext &ctx) { rt.memory().store32(0x08804000u, ctx.gpr[4]); ctx.pc = ctx.gpr[31]; }
void register_generated_functions(Runtime &rt) {
    try { rt.register_function(0x08804000u, &stand_in, "stand_in"); } catch (...) { throw; }
}
}
'@ | Set-Content "$work\game.cpp"
$clang = "$App\toolchain\bin\clang++.exe"
$base = '--no-default-config', '--target=x86_64-w64-mingw32', '-stdlib=libc++'
$defines = Get-Content "$App\share\game-flags.txt"
# Before PowerShell 7.4 a program's failure does not stop the script.
& $clang @base -std=c++20 -O1 -DNDEBUG -march=native -w -ffp-contract=off @defines "-I$App\share\include" -c "$work\game.cpp" -o "$work\game.o"
Assert ($LASTEXITCODE -eq 0) 'the compiler compiles'
& $clang @base -rtlib=compiler-rt -unwindlib=libunwind -fuse-ld=lld -shared "$App\engine\game-imports.a" "$work\game.o" -o "$work\game.dll"
Assert ($LASTEXITCODE -eq 0) 'the compiler links'
