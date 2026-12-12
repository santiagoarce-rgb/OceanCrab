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
# Updates: Windows' own curl.exe reads a release (a local one: the GitHub API
# limits requests per address) into the data folder, whose accent curl never sees.
$releases = Join-Path $env:TEMP 'oceancrab-release'
New-Item -ItemType Directory -Force $releases | Out-Null
'{"tag_name":"v99.0.0","html_url":"https://example.invalid","body":"","assets":[]}' | Set-Content "$releases\release.json"
$env:OCEANCRAB_UPDATE_URL = 'file:///' + ("$releases\release.json" -replace '\\', '/')
$p = Start-Process -Wait -PassThru "$App\OceanCrab.exe" '--check-update'
Assert ($p.ExitCode -eq 0) "the launcher looks for updates (exit $($p.ExitCode))"
Remove-Item Env:OCEANCRAB_UPDATE_URL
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
