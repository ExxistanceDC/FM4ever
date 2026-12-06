# Builds FM4ever for Linux x86-64 from Windows: the SDK and the game cross-compiled with Tools\llvm against
# Tools\linux-sysroot (SteamOS 3.7), with the
# native renderer on Vulkan (fm4_renderer_present; false = the SDK's own Vulkan GPU path). Then the program folder and a tarball to copy to the Steam Deck or any Linux PC.

#
#   powershell -ExecutionPolicy Bypass -File scripts\build\linux\Build-Linux.ps1 [-Out <folder>]
#       [-Sdk <rexglue-sdk source tree>] [-SkipSdk] [-Clean] [-DevTools]
#
#   -DevTools   the development build (FM4EVER_DEV_TOOLS=ON: F10 captures, the thread profile, crash files);
#               without it the end-user build, as a Windows release. The log is on in the
#               development build only (log_level "info" in fm4.toml); the end-user build keeps the player's
#               default, OFF.
#
# -Sdk should be a git worktree of sdk\rexglue-sdk (the SDK's configure writes into its source tree).
#
# Needs the Windows build's generated game code (fm4\generated, written by the out\fm4 build: the code generator
# is not run here) and the sysroot (bootstrap\Install-Toolchain.ps1 -Only linux-sysroot). Writes only under -Out:
#   sdk\  sdk-install\  fm4\       the build trees (about 1.5 GB)
#   FM4ever-linux\                 the program folder: FM4ever, its libraries, fm4.toml, portable.txt, README.txt
#   FM4ever-linux.tar.gz           the same, with Linux file modes
# No game data goes in: the player copies their own Disc 1 and title update files in (README.txt).
#
# The CPU work's build forms. The defaults are the build as before:
#   -CpuLevel v3    FM4ever, the runtime, the GPU plugin and the game code for x86-64-v3 (AVX2, FMA, BMI2: the
#                   Steam Deck's Zen 2 and any PC since 2013-2015) instead of x86-64-v2. -ffp-contract=off at both
#                   levels: no multiply-add the compiler makes up, so the float results are the same bits.
#   -CodeModel small  the default x86-64 code model (direct calls, RIP-relative data) instead of the SDK's large one
#                   (every call and global through the GOT with 64-bit immediates; SDK patch 0127).
#   -Lto            ThinLTO for FM4ever, the runtime and the GPU plugin (not the game code).
#   -LoggingBuild   with -DevTools: a logging test build (FM4EVER_LOGGING_BUILD: the hitch report on without a
#                   setting, said in the log's first lines).
#   -LoggingSplit   with -LoggingBuild: the command thread split in two, the recording thread alone on a core
#                   (FM4EVER_LOGGING_SPLIT).
#
#   -SlotsOnly      without CMake's game code (FM4_LINUX_SLOTS_ONLY): FM4ever, the runtime, the GPU plugin and the
#                   hook slots and exports only; no fm4_game.so, no facades and no tarball. For Build-LinuxSetup.ps1,
#                   whose package never holds the game code (setup builds it with its own plan).
#
#   -CompilerCache  the SDK's and fm4's compiles through sccache (scripts\build\CompilerCache.ps1): empty trees reuse
#                   the objects of an earlier build of the same sources, also one in another -Out or source folder.
#                   Every path is mapped (above), so the objects are the same bytes as without it.
[CmdletBinding()]
param([string]$Out = '', [string]$Sdk = '', [switch]$SkipSdk, [switch]$Clean, [switch]$DevTools,
      [ValidateSet('v2', 'v3')][string]$CpuLevel = 'v2', [ValidateSet('large', 'small')][string]$CodeModel = 'large',
      [switch]$Lto, [switch]$LoggingBuild, [switch]$LoggingSplit, [switch]$SlotsOnly, [switch]$CompilerCache)
$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $PSScriptRoot))
. (Join-Path $Root 'env.ps1') | Out-Null
# -Out by default: linux in the FM4_SCRATCH folder (env.ps1's local settings), else out\linux
if (-not $Out) { $Out = if ($env:FM4_SCRATCH) { Join-Path $env:FM4_SCRATCH 'linux' } else { Join-Path $Root 'out\linux' } }
if (-not $Sdk) { $Sdk = Join-Path $Root 'sdk\rexglue-sdk' }
$sysroot = Join-Path $Root 'Tools\linux-sysroot'
if (-not (Test-Path (Join-Path $sysroot 'usr\lib\libc.so.6'))) {
    throw "no Linux sysroot: run bootstrap\Install-Toolchain.ps1 -Only linux-sysroot"
}
$toolchain = (Join-Path $PSScriptRoot 'linux-x86_64.toolchain.cmake') -replace '\\', '/'
$fwd = { param($p) $p -replace '\\', '/' }
New-Item -ItemType Directory -Force $Out | Out-Null
$sdkBuild = Join-Path $Out 'sdk'
$sdkInstall = Join-Path $Out 'sdk-install'
$fm4Build = Join-Path $Out 'fm4'
$dist = Join-Path $Out 'FM4ever-linux'
if ($Clean) {
    # Only this script's own trees under -Out.
    foreach ($d in @($sdkBuild, $sdkInstall, $fm4Build, $dist)) {
        if (Test-Path $d) { & (Join-Path $Root 'scripts\run\Recycle-Item.ps1') -Path $d }
    }
}

function Invoke-Step($what, [scriptblock]$step) {
    Write-Host "== $what"
    $t0 = Get-Date
    & $step
    if ($LASTEXITCODE -ne 0) { throw "$what failed (exit code $LASTEXITCODE)" }
    Write-Host ("   {0:N0} s" -f ((Get-Date) - $t0).TotalSeconds)
}

# No build-machine folder in the binaries: source paths in the macros and the line tables are relative to the
# repository root (the SDK's to sdk/rexglue-sdk, the build trees' to -Out), as the Windows build does for its macros.
$rootMap = "-ffile-prefix-map=$(& $fwd $Root)/="
$sdkMap = "-ffile-prefix-map=$(& $fwd (Resolve-Path $Sdk).Path)/=sdk/rexglue-sdk/"
$outMap = "-ffile-prefix-map=$(& $fwd (Resolve-Path $Out).Path)/="
$march = if ($CpuLevel -eq 'v3') { '-march=x86-64-v3' } else { '-march=x86-64-v2' }
$flags = "$march -ffp-contract=off -gline-tables-only -fdebug-compilation-dir=. $sdkMap $rootMap $outMap"
# ThinLTO: the host code only (the SDK's libraries and FM4ever); the game code (fm4_game.so) keeps its own flags.
$ltoFlags = @()
if ($Lto) { $ltoFlags = @('-DCMAKE_INTERPROCEDURAL_OPTIMIZATION=ON', '-DCMAKE_POLICY_DEFAULT_CMP0069=NEW') }
Write-Host "Linux build: $CpuLevel, code model $CodeModel$(if ($Lto) { ', ThinLTO' })"
# The compile cache's base folders: the ones the prefix maps above take out.
. (Join-Path $Root 'scripts\build\CompilerCache.ps1')
$launcher = Get-CompilerCacheArgs -Enable:$CompilerCache -BaseDirs $Root, (Resolve-Path $Sdk).Path, (Resolve-Path $Out).Path

if (-not $SkipSdk) {
    Invoke-Step 'SDK: configure' {
        cmake -S $Sdk -B $sdkBuild -G Ninja --toolchain $toolchain -DCMAKE_BUILD_TYPE=Release @launcher `
            "-DCMAKE_C_FLAGS=$flags" "-DCMAKE_CXX_FLAGS=$flags" "-DCMAKE_INSTALL_PREFIX=$(& $fwd $sdkInstall)" `
            "-DREXGLUE_X64_CODE_MODEL=$CodeModel" @ltoFlags -DCMAKE_EXPORT_COMPILE_COMMANDS=ON `
            -DREXGLUE_BUILD_TESTS=OFF -DREXGLUE_DXBC_TRANSLATOR=ON -DREXGLUE_REGISTER_PACKAGE=OFF | Out-Host
    }
    Invoke-Step 'SDK: build' { ninja -C $sdkBuild | Select-Object -Last 3 | Out-Host }
    Invoke-Step 'SDK: install' { cmake --install $sdkBuild | Out-Null }
}

# The stand-in for the code generator (scripts\build\linux\codegen_check.c), a host program.
$check = Join-Path $Out 'fm4-codegen-check.exe'
Invoke-Step 'codegen check (host)' {
    clang --target=x86_64-pc-windows-msvc -O2 -D_CRT_SECURE_NO_WARNINGS (Join-Path $PSScriptRoot 'codegen_check.c') -o $check
}

Invoke-Step 'fm4: configure' {
    cmake -S (Join-Path $Root 'fm4') -B $fm4Build -G Ninja --toolchain $toolchain -DCMAKE_BUILD_TYPE=Release `
        "-DCMAKE_C_FLAGS=$flags" "-DCMAKE_CXX_FLAGS=$flags" "-DCMAKE_PREFIX_PATH=$(& $fwd $sdkInstall)" @launcher `
        "-DFM4_CODEGEN_CHECK=$(& $fwd $check)" -DFM4_RENDERER_LIVE_VULKAN=ON -DFM4_RENDERER_TESTS=OFF `
        "-DREXGLUE_X64_CODE_MODEL=$CodeModel" @ltoFlags -DCMAKE_EXPORT_COMPILE_COMMANDS=ON `
        "-DFM4EVER_DEV_TOOLS=$(if ($DevTools) { 'ON' } else { 'OFF' })" -DFM4EVER_UNRELEASED=OFF `
        "-DFM4EVER_LOGGING_BUILD=$(if ($LoggingBuild) { 'ON' } else { 'OFF' })" `
        "-DFM4EVER_LOGGING_SPLIT=$(if ($LoggingSplit) { 'ON' } else { 'OFF' })" `
        "-DFM4_LINUX_SLOTS_ONLY=$(if ($SlotsOnly) { 'ON' } else { 'OFF' })" |
        Select-Object -Last 3 | Out-Host
}
Invoke-Step 'fm4: build' { ninja -C $fm4Build | Select-Object -Last 3 | Out-Host }
Write-CompilerCacheStats

# The program folder. Portable (portable.txt): the log, saves and caches stay inside it.
Write-Host "== program folder: $dist"
if (Test-Path $dist) { & (Join-Path $Root 'scripts\run\Recycle-Item.ps1') -Path $dist }
New-Item -ItemType Directory -Force $dist, (Join-Path $dist 'game'), (Join-Path $dist 'update') | Out-Null
$distFiles = if ($SlotsOnly) { @('FM4ever') } else { @('FM4ever', 'fm4_game.so', 'fm4_XMediaFacade_default.so', 'fm4_SpeechFacade_default.so') }
foreach ($f in $distFiles) {
    Copy-Item (Join-Path $fm4Build $f) $dist
}
foreach ($f in 'librexruntime.so', 'librexgpu-xenos.so') { Copy-Item (Join-Path $sdkInstall "lib\$f") $dist }
# The pipeline key list in bin/, where FM4ever reads it (as bin\ on Windows): with the game's shader-load
# hooks, the listed pipelines are built on the workers from the shaders' creation.
New-Item -ItemType Directory -Force (Join-Path $dist 'bin') | Out-Null
Copy-Item (Join-Path $Root 'fm4\shipped\pipeline-keys.fm4pkey') (Join-Path $dist 'bin')
# The paint-name table beside it, where the colour screen's line reads it: a development aid, so with -DevTools
# only (the end-user build has no such line). The development build puts it in its bin\;
# a source tree without the table builds without it, and the line then shows its placeholder.
$paintNames = Join-Path $fm4Build 'bin\paint-names.tsv'
if ($DevTools -and (Test-Path -LiteralPath $paintNames)) { Copy-Item $paintNames (Join-Path $dist 'bin') }
Copy-Item (Join-Path $Root 'THIRD-PARTY-NOTICES.txt'), (Join-Path $Root 'LICENSE.md') $dist
Copy-Item (Join-Path $Root 'scripts\linux\fm4ever.sh') $dist
# The test steps as the folder's README, when the tree has them.
$bootSteps = Join-Path $Root 'scripts\linux\deck-boot-steps.md'
if (Test-Path -LiteralPath $bootSteps) { Copy-Item $bootSteps (Join-Path $dist 'README.txt') }
[IO.File]::WriteAllText((Join-Path $dist 'portable.txt'), "Everything FM4ever writes stays in this folder.`n",
                        (New-Object Text.UTF8Encoding $false))
# fm4.toml: the player's config (fm4\config\runtime.toml) with the native renderer presenting, and with -DevTools
# the log on.
$toml = foreach ($l in [IO.File]::ReadAllLines((Join-Path $Root 'fm4\config\runtime.toml'))) {
    if ($DevTools -and $l -match '^log_level\s*=') { 'log_level = "info"' }
    elseif ($l -match '^fm4_renderer_present\s*=') { 'fm4_renderer_present = true' }
    else { $l }
}
$toml = @($toml) + @('', '# --- Linux ------------------------------------------------------------------------------',
                     '# FM4ever''s native renderer draws the game on Vulkan (fm4_renderer_present = true, above). To draw with',
                     '# the SDK''s own Vulkan GPU path instead, set fm4_renderer_present = false.',
                     '# The SDK''s path: the exact way of drawing the game''s colour formats and blending, as',
                     '# render_target_path_d3d12 = "rov" on Windows ("fbo", the host render targets, leaves races black after',
                     '# their first frames).',
                     'render_target_path_vulkan = "fsi"',
                     '# The native renderer: EDRAM depth loads in one pass where the GPU writes stencil from shaders (AMD).',
                     '# false: the 9-pass way, should depth or stencil misdraw.',
                     'fm4_vulkan_stencil_export = true')
[IO.File]::WriteAllText((Join-Path $dist 'fm4.toml'), ((@($toml) -join "`n").TrimEnd("`n") + "`n"),
                        (New-Object Text.UTF8Encoding $false))
# A run on Linux starts from fm4ever.sh, whose line endings must stay LF.
if ([IO.File]::ReadAllText((Join-Path $dist 'fm4ever.sh')).Contains("`r")) { throw 'fm4ever.sh has CR line endings' }

$size = (Get-ChildItem $dist -Recurse -File | Measure-Object Length -Sum).Sum
if ($SlotsOnly) {
    # Without the game code the folder doesn't run on its own: no tarball (an earlier one is not this build's).
    $tarball = Join-Path $Out 'FM4ever-linux.tar.gz'
    if (Test-Path -LiteralPath $tarball) { & (Join-Path $Root 'scripts\run\Recycle-Item.ps1') -Path $tarball }
    Write-Host ("Linux build (no game code): {0} ({1:N0} MB)" -f $dist, ($size / 1MB))
    return
}
$tarball = Join-Path $Out 'FM4ever-linux.tar.gz'
Invoke-Step 'tarball' { python -I (Join-Path $PSScriptRoot 'pack_linux.py') $dist $tarball }
Write-Host ("Linux build: {0} ({1:N0} MB), {2}" -f $dist, ($size / 1MB), $tarball)
