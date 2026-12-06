<#
.SYNOPSIS
    Builds and installs the ReXGlue SDK (sdk\rexglue-sdk) for the Windows build: rexruntime.dll, rexgpu-xenos.dll,
    the code generator and the libraries the game build links.
.DESCRIPTION
    The SDK as the FM4ever build uses it: Clang and LLD from the portable toolchain (bootstrap\Install-Toolchain.ps1,
    then . .\env.ps1), Ninja Multi-Config, x86-64-v2, the Vulkan backend on. The source folders are mapped out of the
    macros and the PDB names (-fmacro-prefix-map, /pdbaltpath), so no folder of the building PC is in the binaries.
    The game build (fm4\) then finds the SDK through CMAKE_PREFIX_PATH=<-Install>.

    rexruntime.dll statically links FFmpeg and libmspack (LGPL 2.1, THIRD-PARTY-NOTICES.txt): to use a modified copy
    of either, change it in the SDK's thirdparty tree, run this script and put the new rexruntime.dll in place of the
    released one.

    A fresh clone first applies the patch queue to the SDK: scripts\build\Apply-SdkPatches.ps1.

    -CompilerCache compiles through sccache (Tools\sccache, scripts\build\CompilerCache.ps1): an empty build tree reuses
    the objects of an earlier build of the same sources in the same folders (for another copy of the sources, build it
    through a junction at the earlier path). Without it the tree builds as before (a tree configured with the cache
    drops it again).
.EXAMPLE
    . .\env.ps1; scripts\build\Build-Sdk.ps1
.EXAMPLE
    scripts\build\Build-Sdk.ps1 -Build C:\work\sdk -Install C:\work\sdk-install -Tests
#>
[CmdletBinding()]
param(
    [string]$Sdk = '',
    [string]$Build = '',
    [string]$Install = '',
    [ValidateSet('Release', 'RelWithDebInfo')][string]$Config = 'Release',
    [switch]$Tests,
    [switch]$CompilerCache
)
$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (-not $Sdk) { $Sdk = Join-Path $Root 'sdk\rexglue-sdk' }
if (-not $Build) { $Build = Join-Path $Root 'out\sdk' }
if (-not $Install) { $Install = Join-Path $Root 'out\sdk-install' }
if (-not (Test-Path -LiteralPath (Join-Path $Sdk 'CMakeLists.txt'))) {
    throw "no SDK source at $Sdk (git submodule update --init, then scripts\build\Apply-SdkPatches.ps1)"
}
if (-not (Get-Command clang -ErrorAction SilentlyContinue)) { throw 'clang not found: run . .\env.ps1 first' }
$Sdk = (Resolve-Path -LiteralPath $Sdk).Path
# CMake and the compilers write warnings to stderr, which Windows PowerShell 5.1 makes error records when the output is
# redirected: the exit codes decide.
$ErrorActionPreference = 'Continue'
# __FILE__ in the SDK's log and assert macros relative to the folder that holds sdk\rexglue-sdk
$map = ((Split-Path -Parent (Split-Path -Parent $Sdk)) -replace '\\', '/').TrimEnd('/') + '/'
$cflags = "-march=x86-64-v2 -gline-tables-only -fmacro-prefix-map=$map="
$ldflags = '-Wl,/DEBUG -Wl,/OPT:REF -Wl,/OPT:ICF -Wl,/pdbaltpath:%_PDB%'
# The compile cache without base folders: a Windows build's objects name their folders (CompilerCache.ps1).
. (Join-Path $PSScriptRoot 'CompilerCache.ps1')
$launcher = Get-CompilerCacheArgs -Enable:$CompilerCache
& cmake -S $Sdk -B $Build -G 'Ninja Multi-Config' '-DCMAKE_CONFIGURATION_TYPES=Release;RelWithDebInfo' @launcher `
    -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_LINKER_TYPE=LLD `
    "-DCMAKE_C_FLAGS=$cflags" "-DCMAKE_CXX_FLAGS=$cflags" `
    "-DCMAKE_EXE_LINKER_FLAGS=$ldflags" "-DCMAKE_SHARED_LINKER_FLAGS=$ldflags" `
    "-DCMAKE_INSTALL_PREFIX=$Install" "-DREXGLUE_BUILD_TESTS=$(if ($Tests) { 'ON' } else { 'OFF' })" `
    -DREXGLUE_USE_VULKAN=ON -DREXGLUE_REGISTER_PACKAGE=OFF
if ($LASTEXITCODE) { throw 'SDK configure failed' }
& cmake --build $Build --config $Config
if ($LASTEXITCODE) { throw 'SDK build failed' }
Write-CompilerCacheStats
& cmake --install $Build --config $Config
if ($LASTEXITCODE) { throw 'SDK install failed' }
Write-Output "SDK built ($Config) and installed: $Install"
