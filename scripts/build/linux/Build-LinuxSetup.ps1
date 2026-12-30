# Builds FM4ever Setup for Linux and packs FM4ever's Linux program folder with it (the Linux part), from
# Windows with the portable toolchain: what a player copies to a Steam Deck or another Linux PC, unpacks, and starts
# FM4ever-Setup from. Setup then installs the game files from the player's own
# disc files, makes the profile, and builds the game code on that machine; nothing of the game is in the package.
#
#   powershell -ExecutionPolicy Bypass -File scripts\build\linux\Build-LinuxSetup.ps1 [-Out <folder>]
#       [-SkipGame] [-SkipKitBuild] [-SkipConverterStage] [-Sdk <a git worktree of sdk\rexglue-sdk>] [-DevTools]
#       [-NoAppImage] [-Jobs <n>]
#
#   -SkipGame       use the Linux game build already in <Out>\game (scripts\build\linux\Build-Linux.ps1 -Out <Out>\game)
#   -SkipKitBuild   keep <Out>\gamecode's hashes (the cross build of the game code that gives expected.json)
#   -SkipConverterStage  use <Out>\convert-stage as it is (the converter's scripts staged by an earlier run)
#   -Sdk, -DevTools passed to Build-Linux.ps1: the SDK's source tree, and the development build instead of the
#                   end-user one (the released package is the end-user build, as a Windows release)
#   -NoAppImage     the tar.gz only
#   -Jobs           the AppImage's compressors at once (tar2sqfs -j; default: every core)
#   -KitLevel       the game code's CPU levels built for the kit's hashes: both (the default, what a release needs),
#                   or v3 / v2 alone (a Steam Deck test: the Deck is x86-64-v3; a release refuses such a kit)
#   -CompilerCache  every CMake compile here and in Build-Linux.ps1 through sccache (scripts\build\CompilerCache.ps1):
#                   an empty -Out reuses the objects of an earlier build of the same sources, also one in another
#                   folder (setup's tools for this PC, a Windows build: the same folders only). The game code's kit
#                   build (fm4ever-gamebuild) is not cached.
#
# Needs the Windows build's generated game code (fm4\generated) and Tools\linux-sysroot, Tools\llvm-linux,
# Tools\python-linux, Tools\fonts-selawik, Tools\fonts-barlow, Tools\fonts-dejavu, Tools\fonts-liberation (bootstrap\Install-Toolchain.ps1). Writes only under -Out:
#   game\                    the Linux game build (Build-Linux.ps1): FM4ever, the runtime, the GPU plugin
#   setup-linux\             setup cross-built for Linux (FM4ever-Setup, fm4native.so, fm4ever_setup_tests)
#   setup-win\               setup's tools for this PC (fm4ever-gamebuild, for the hashes)
#   gamecode\                the game code built here with the Linux plan, both CPU levels (-KitLevel): expected.json
#   stage\FM4ever\           the program folder as it is packed
#   FM4ever-linux-setup.tar.gz         the package (with Linux file modes and the Python's links)
#   FM4ever-Setup-x86_64.AppImage      the same program folder as one file to double-click: the AppImage
#                                      runtime (Tools\appimage) and a zstd squashfs of the folder made by tar2sqfs
#                                      (Tools\squashfs-tools-ng); its AppRun is FM4ever-Setup, which copies the folder
#                                      into the install and starts it there (setup\core\include\fm4setup\program_copy.h)
#   FM4ever-linux-setup-tests.tar.gz   setup's core tests for Linux, with the repository files they read
# The game code built here (gamecode\) is for the hashes only: it never goes into a package.
[CmdletBinding()]
param([string]$Out = '', [switch]$SkipGame, [switch]$SkipKitBuild, [string]$Sdk = '',
      [switch]$DevTools, [switch]$NoAppImage, [int]$Jobs = 0, [switch]$SkipConverterStage,
      [ValidateSet('both', 'v3', 'v2')][string]$KitLevel = 'both', [switch]$CompilerCache)
if ($Jobs -le 0) { $Jobs = [Environment]::ProcessorCount }
$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $PSScriptRoot))
. (Join-Path $Root 'env.ps1') | Out-Null
# -Out by default: 14-linux in the FM4_SCRATCH folder (env.ps1's local settings), else out\linux-setup
if (-not $Out) { $Out = if ($env:FM4_SCRATCH) { Join-Path $env:FM4_SCRATCH '14-linux' } else { Join-Path $Root 'out\linux-setup' } }
$fwd = { param($p) $p -replace '\\', '/' }
$recycle = Join-Path $Root 'scripts\run\Recycle-Item.ps1'
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path

function Invoke-Step($what, [scriptblock]$step) {
    Write-Host "== $what"
    $t0 = Get-Date
    & $step
    if ($LASTEXITCODE -ne 0) { throw "$what failed (exit code $LASTEXITCODE)" }
    Write-Host ("   {0:N0} s" -f ((Get-Date) - $t0).TotalSeconds)
}
function Need($path, $what) { if (-not (Test-Path -LiteralPath $path)) { throw "missing $what`: $path" } }

$tools = Join-Path $Root 'Tools'
$llvmLinux = Join-Path $tools 'llvm-linux\bin'
Need (Join-Path $llvmLinux 'clang-22') 'the Linux clang (Install-Toolchain.ps1 -Only llvm-linux)'
$pyTar = Get-ChildItem (Join-Path $tools 'python-linux') -Filter 'cpython-*.tar.gz' | Select-Object -First 1
$wheels = @(Get-ChildItem (Join-Path $tools 'python-linux') -Filter '*.whl')
if (-not $pyTar -or $wheels.Count -lt 2) { throw 'missing Tools\python-linux (Install-Toolchain.ps1 -Only python-linux,numpy-linux,pillow-linux)' }
foreach ($f in 'fonts-selawik\selawk.ttf', 'fonts-selawik\selawkb.ttf', 'fonts-barlow\Barlow-Regular.ttf',
           'fonts-dejavu\ttf\DejaVuSans.ttf', 'fonts-dejavu\ttf\DejaVuSans-Bold.ttf',
           'fonts-liberation\LiberationSans-Regular.ttf', 'fonts-liberation\LiberationSans-Bold.ttf') { Need (Join-Path $tools $f) 'a font' }

# 1. The Linux game (FM4ever, the runtime, the GPU plugin), and the hook slots and exports its game code gets; not
# CMake's fm4_game.so and facades (-SlotsOnly), which the package never holds.
$game = Join-Path $Out 'game'
# The compile cache's base folders (the Linux builds map their paths): Build-Linux.ps1's, which reuses this server,
# and this -Out.
. (Join-Path $Root 'scripts\build\CompilerCache.ps1')
New-Item -ItemType Directory -Force $game | Out-Null
$sdkDir = if ($Sdk) { (Resolve-Path $Sdk).Path } else { Join-Path $Root 'sdk\rexglue-sdk' }
$launcher = Get-CompilerCacheArgs -Enable:$CompilerCache -BaseDirs $Root, $sdkDir, $Out, $game
if (-not $SkipGame) {
    $gameArgs = @('-Out', $game, '-SlotsOnly')
    if ($Sdk) { $gameArgs += @('-Sdk', $Sdk) }
    if ($DevTools) { $gameArgs += '-DevTools' }
    if ($CompilerCache) { $gameArgs += '-CompilerCache' }
    Invoke-Step 'the Linux game build (Build-Linux.ps1)' {
        powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'Build-Linux.ps1') @gameArgs | Out-Host
    }
}
$gameDist = Join-Path $game 'FM4ever-linux'
$sdkInstall = Join-Path $game 'sdk-install'
$slotsDir = Join-Path $game 'fm4\game_dll'
foreach ($p in (Join-Path $gameDist 'FM4ever'), (Join-Path $sdkInstall 'lib\librexruntime.so'), (Join-Path $sdkInstall 'bin\rexglue'),
               (Join-Path $slotsDir 'fm4_game_slots.cpp'), (Join-Path $slotsDir 'fm4_game.map')) { Need $p 'the Linux game build' }

# 2. Setup for Linux (cross), and 3. its tools for this PC.
$toolchain = & $fwd (Join-Path $PSScriptRoot 'linux-x86_64.toolchain.cmake')
$project = Join-Path $PSScriptRoot 'setup-project'
$rootMap = "-ffile-prefix-map=$(& $fwd $Root)/="
$outMap = "-ffile-prefix-map=$(& $fwd $Out)/="
$flags = "-march=x86-64-v2 $rootMap $outMap"
$setupLinux = Join-Path $Out 'setup-linux'
Invoke-Step 'setup for Linux: configure' {
    cmake -S $project -B $setupLinux -G Ninja --toolchain $toolchain -DCMAKE_BUILD_TYPE=Release @launcher "-DCMAKE_C_FLAGS=$flags" `
        "-DCMAKE_CXX_FLAGS=$flags" "-DCMAKE_PREFIX_PATH=$(& $fwd $sdkInstall)" `
        "-DSDL3_DIR=$(& $fwd (Join-Path $sdkInstall 'lib\cmake\SDL3'))" | Select-Object -Last 1 | Out-Host
}
Invoke-Step 'setup for Linux: build' { ninja -C $setupLinux | Select-Object -Last 2 | Out-Host }
Write-CompilerCacheStats
# setup's tools for this PC are a Windows build: the cache without base folders (CompilerCache.ps1).
$launcher = Get-CompilerCacheArgs -Enable:$CompilerCache
$setupWin = Join-Path $Out 'setup-win'
$llvm = & $fwd (Join-Path $tools 'llvm\bin')
Invoke-Step 'setup''s tools for this PC: configure' {
    cmake -S $project -B $setupWin -G Ninja -DCMAKE_BUILD_TYPE=Release @launcher "-DCMAKE_C_COMPILER=$llvm/clang.exe" `
        "-DCMAKE_CXX_COMPILER=$llvm/clang++.exe" "-DCMAKE_LINKER=$llvm/lld-link.exe" "-DCMAKE_CXX_FLAGS=-march=x86-64-v2" `
        "-DCMAKE_RC_COMPILER=$(& $fwd (Join-Path $tools 'msvc\Windows Kits\10\bin\10.0.26100.0\x64\rc.exe'))" `
        "-DCMAKE_PREFIX_PATH=$(& $fwd (Join-Path $Root 'out\sdk-install'))" "-DSDL3_DIR=$(& $fwd (Join-Path $Root 'out\sdk-install\cmake'))" |
        Select-Object -Last 1 | Out-Host
}
Invoke-Step 'setup''s tools for this PC: build' { ninja -C $setupWin fm4ever_gamebuild | Select-Object -Last 1 | Out-Host }
Write-CompilerCacheStats

# 4. The game code with setup's Linux plan, here, from the Windows build's generated code: its SHA-256s are what setup
# on the player's machine checks its own build against (expected.json). Both CPU levels.
$clangResource = (& (Join-Path $tools 'llvm\bin\clang.exe') -print-resource-dir).Trim()
$clangInclude = Join-Path $clangResource 'include'
$sdkInclude = Join-Path $sdkInstall 'include'
$gamecode = Join-Path $Out 'gamecode'
$expected = Join-Path $gamecode 'expected.json'
# The work folders of the levels built (-KitLevel): their dependency lists give the kit's headers.
$kitWork = @(switch ($KitLevel) {
    'both' { (Join-Path $gamecode 'work'), (Join-Path $gamecode 'work-v3') }
    'v3' { Join-Path $gamecode 'work-v3' }
    'v2' { Join-Path $gamecode 'work' }
})
if (-not $SkipKitBuild -or -not (Test-Path $expected)) {
    New-Item -ItemType Directory -Force $gamecode | Out-Null
    Invoke-Step "the game code with the Linux plan (for its hashes; levels: $KitLevel)" {
        & (Join-Path $setupWin 'setup\fm4ever_gamebuild.exe') --target linux --clang (Join-Path $tools 'llvm\bin\clang.exe') `
            --lld (Join-Path $tools 'llvm\bin\ld.lld.exe') --clang-include $clangInclude --sdk-include $sdkInclude `
            --runtime-lib (Join-Path $sdkInstall 'lib\librexruntime.so') --generated (Join-Path $Root 'fm4\generated') `
            --slots (Join-Path $slotsDir 'fm4_game_slots.cpp') --version-script (Join-Path $slotsDir 'fm4_game.map') `
            --work (Join-Path $gamecode 'work') --work-v3 (Join-Path $gamecode 'work-v3') --levels $KitLevel `
            --expected-out $expected | Out-Host
    }
}

# Every name the game code leaves undefined must come from the runtime or the C library FM4ever loads, and the main
# module must export every name FM4ever takes from it.
Invoke-Step 'the game code''s imports and exports' {
    python -I (Join-Path $PSScriptRoot 'check_game_so.py') --nm (Join-Path $tools 'llvm\bin\llvm-nm.exe') `
        --exe (Join-Path $gameDist 'FM4ever') --runtime (Join-Path $sdkInstall 'lib\librexruntime.so') `
        --sysroot (Join-Path $tools 'linux-sysroot') --map (Join-Path $slotsDir 'fm4_game.map') `
        --readelf (Join-Path $tools 'llvm\bin\llvm-readelf.exe') @kitWork | Out-Host
}

# 5. The program folder.
$stage = Join-Path $Out 'stage'
$dist = Join-Path $stage 'FM4ever'
if (Test-Path $stage) { & $recycle -Path $stage }
New-Item -ItemType Directory -Force $dist, (Join-Path $dist 'bin'), (Join-Path $dist 'fonts') | Out-Null
Write-Host "== program folder: $dist"
# FM4ever and what it loads beside it; never the game code (fm4_game.so, the facades): setup builds those.
foreach ($f in 'FM4ever', 'librexruntime.so', 'librexgpu-xenos.so', 'fm4ever.sh') { Copy-Item (Join-Path $gameDist $f) $dist }
Copy-Item (Join-Path $setupLinux 'FM4ever-Setup') $dist
Copy-Item (Join-Path $Root 'content\inventory.json') (Join-Path $dist 'bin')
# The pipeline key list, as the Windows release has it (ReleaseFiles.ps1): bin/, beside inventory.json.
Copy-Item (Join-Path $gameDist 'bin\pipeline-keys.fm4pkey') (Join-Path $dist 'bin')
# The paint-name table (shipped since 0.7.5), as the Windows release has it: bin/.
Copy-Item (Join-Path $gameDist 'bin\paint-names.tsv') (Join-Path $dist 'bin')
Copy-Item (Join-Path $Root 'THIRD-PARTY-NOTICES.txt'), (Join-Path $Root 'LICENSE.md') $dist
foreach ($f in 'fonts-selawik\selawk.ttf', 'fonts-selawik\selawkb.ttf', 'fonts-barlow\Barlow-Regular.ttf',
           'fonts-dejavu\ttf\DejaVuSans.ttf', 'fonts-dejavu\ttf\DejaVuSans-Bold.ttf',
           'fonts-liberation\LiberationSans-Regular.ttf', 'fonts-liberation\LiberationSans-Bold.ttf') {
    Copy-Item (Join-Path $tools $f) (Join-Path $dist 'fonts')
}
# FM4ever's artwork (art\: the controller prompts and the loading screen's pad outlines setup finishes on the
# player's machine, the achievement pop-up's logo and sound, the wide pictures), the Windows release's list;
# RUN BENCHMARK's replay (benchmark\), without which the row is hidden.
. (Join-Path $Root 'scripts\build\ReleaseFiles.ps1')
Copy-ReleaseArt -Root $Root -Dist $dist
Copy-ReleaseBenchmark -Root $Root -Dist $dist
# Linux only: the icon of the app menu's entries and Steam's shortcut (the player's FM4ever icon), and Game
# Mode's artwork for the shortcut from data\art\steam\ (portrait.png 600x900, wide.png 920x430, hero.png 1920x620,
# logo.png), whichever the player has picked: setup copies those that are here (steam_shortcuts.h GridArtPlan).
$iconSrc = Join-Path $Root 'data\art\icon\FM4ever_256.png'
Need $iconSrc 'FM4ever''s icon'
New-Item -ItemType Directory -Force (Join-Path $dist 'art\linux') | Out-Null
Copy-Item $iconSrc (Join-Path $dist 'art\linux\fm4ever.png')
# Setup's own icon, black on white as on Windows (make_icon.py setup, the
# Linux setup showed the game's red one): its menu entry and its window.
Invoke-Step 'setup''s icon (black on white)' {
    python (Join-Path $Root 'scripts\build\make_icon.py') setup (Split-Path $iconSrc) (Join-Path $Out 'FM4ever-Setup.ico') `
        --png (Join-Path $dist 'art\linux\fm4ever-setup.png') | Out-Host
}
foreach ($s in 'portrait.png', 'wide.png', 'hero.png', 'logo.png') {
    $from = Join-Path $Root "data\art\steam\$s"
    if (Test-Path $from) {
        New-Item -ItemType Directory -Force (Join-Path $dist 'art\linux\steam') | Out-Null
        Copy-Item $from (Join-Path $dist "art\linux\steam\$s")
    }
}
# fm4.toml: the Linux build's (the player's config; the log on only with -DevTools), and the game-code check every package has
# (scripts\build\ReleaseFiles.ps1): the game starts only once setup has built and checked its code.
$toml = [IO.File]::ReadAllText((Join-Path $gameDist 'fm4.toml')).TrimEnd("`n") + "`n`n" +
        "# --- Game code -------------------------------------------------------------------------`n" +
        "# At each start the game checks that its game code was made for this version; if not, it stops and`n" +
        "# offers to open setup, which makes it. false turns the check off, if the message ever comes up when`n" +
        "# setup has just finished.`n" +
        "fm4_require_game_stamp = true`n"
[IO.File]::WriteAllText((Join-Path $dist 'fm4.toml'), $toml, (New-Object Text.UTF8Encoding $false))
# The game-code kit (setup\core\src\gamebuild.cpp, FindGameBuildKit): Linux clang and lld (their symbols stripped),
# the code generator, the headers this build read, our function map, partitions, hook slots, exports and hashes.
$kit = Join-Path $dist 'gamebuild'
# The kit's version.txt: FM4EVER_VERSION, as the game it belongs to.
$fm4Version = [regex]::Match([IO.File]::ReadAllText((Join-Path $Root 'fm4\CMakeLists.txt')), '(?m)^\s*set\(FM4EVER_VERSION\s+([0-9.]+)\s*\)').Groups[1].Value
if (-not $fm4Version) { throw 'no FM4EVER_VERSION in fm4\CMakeLists.txt' }
New-Item -ItemType Directory -Force (Join-Path $kit 'bin'), (Join-Path $kit 'lib') | Out-Null
& (Join-Path $tools 'llvm\bin\llvm-strip.exe') --strip-all -o (Join-Path $kit 'bin\clang') (Join-Path $llvmLinux 'clang-22')
& (Join-Path $tools 'llvm\bin\llvm-strip.exe') --strip-all -o (Join-Path $kit 'bin\lld') (Join-Path $llvmLinux 'lld')
Copy-Item (Join-Path $sdkInstall 'bin\rexglue') (Join-Path $kit 'bin')
$stubArgs = @('--target=x86_64-pc-linux-gnu', '-O2', '-fPIC', '-shared', '-nostdlib', '-fuse-ld=lld',
              "-Wl,--version-script=$(Join-Path $PSScriptRoot 'libxml2_stub.map')", '-Wl,-soname,libxml2.so.2', '-Wl,--build-id=none',
              '-o', (Join-Path $kit 'lib\libxml2.so.2'), (Join-Path $PSScriptRoot 'libxml2_stub.c'))
Invoke-Step 'lld''s stand-in libxml2' { & (Join-Path $tools 'llvm\bin\clang.exe') @stubArgs }
Invoke-Step 'the kit''s headers and files' {
    python -I (Join-Path $PSScriptRoot 'stage_linux_kit.py') --dest $kit --clang-include $clangInclude --sdk-include $sdkInclude `
        --config (Join-Path $Root 'fm4\config') --generated (Join-Path $Root 'fm4\generated') `
        --slots (Join-Path $slotsDir 'fm4_game_slots.cpp') --map (Join-Path $slotsDir 'fm4_game.map') --expected $expected `
        --version $fm4Version @kitWork | Out-Host
}
# The car converter's scripts and bundled files (scripts\build\stage_converter.py, without its Windows Python;
# precompiled by this PC's Python 3.13), with fm4native.so beside fzip.py. The Linux Python goes in at packing.
$convStage = Join-Path $Out 'convert-stage'
if ($SkipConverterStage) { Need (Join-Path $convStage 'convert') 'an earlier run''s converter stage' }
else { Invoke-Step 'the converter''s scripts' {
    python (Join-Path $Root 'scripts\build\stage_converter.py') $convStage --native (Join-Path $setupLinux 'setup\fm4native.so') --no-python |
        Select-Object -Last 1 | Out-Host
} }
Copy-Item (Join-Path $convStage 'convert') (Join-Path $dist 'convert') -Recurse
# The shell script must keep LF line endings.
if ([IO.File]::ReadAllText((Join-Path $dist 'fm4ever.sh')).Contains("`r")) { throw 'fm4ever.sh has CR line endings' }

$tarball = Join-Path $Out 'FM4ever-linux-setup.tar.gz'
# sitecustomize.py: Windows' file names on Linux for the converters (a name that differs only in case finds the file;
# the player's Deck), in the Python's site-packages so every Python start loads it.
$packArgs = @('-I', (Join-Path $PSScriptRoot 'stage_linux_setup.py'), '--dir', $dist, '--python-tar', $pyTar.FullName,
              '--site-file', (Join-Path $PSScriptRoot 'sitecustomize.py')) +
            @($wheels | ForEach-Object { '--wheel'; $_.FullName })
if ($NoAppImage) {
    Invoke-Step 'the package' { python @packArgs --out $tarball | Out-Host }
} else {
    $runtime = Get-ChildItem (Join-Path $tools 'appimage') -Filter 'runtime-x86_64-*' | Select-Object -First 1
    $tar2sqfs = Join-Path $tools 'squashfs-tools-ng\bin\tar2sqfs.exe'
    if (-not $runtime) { throw 'missing Tools\appimage (Install-Toolchain.ps1 -Only appimage-runtime)' }
    Need $tar2sqfs 'tar2sqfs (Install-Toolchain.ps1 -Only squashfs-tools-ng)'
    $sqfs = Join-Path $Out 'appimage.sqfs'
    $manifest = Join-Path $Out 'appimage-manifest.json'
    $appimage = Join-Path $Out 'FM4ever-Setup-x86_64.AppImage'
    # The tar.gz, and the AppImage's tar piped straight into tar2sqfs (no tar on disk), side by side. tar2sqfs: zstd at
    # level 19 (the runtime reads zstd), 1 MiB blocks (the copy reads the image once, start to end), -Jobs compressors;
    # the folder FM4ever becomes the image's root, so AppRun is at its top.
    Invoke-Step 'the package, and the AppImage''s squashfs beside it' {
        $q = { param($a) '"' + $a + '"' }
        $py = (Get-Command python).Source
        $common = ($packArgs | ForEach-Object { & $q $_ }) -join ' '
        $p1 = Start-Process $py -ArgumentList "$common --out $(& $q $tarball)" -NoNewWindow -PassThru `
            -RedirectStandardOutput (Join-Path $Out 'pack-targz.log')
        $pipe = "$(& $q $py) $common --out - --appimage-icon $(& $q $iconSrc) --manifest $(& $q $manifest) | " +
                "$(& $q $tar2sqfs) -q -f -r FM4ever -c zstd -X level=19 -b 1048576 -j $Jobs $(& $q $sqfs)"
        $p2 = Start-Process cmd.exe -ArgumentList "/d /s /c `"$pipe`"" -NoNewWindow -PassThru
        $p1.WaitForExit(); $p2.WaitForExit()
        Get-Content (Join-Path $Out 'pack-targz.log') | Out-Host
        $global:LASTEXITCODE = [Math]::Max($p1.ExitCode, $p2.ExitCode)
    }
    Invoke-Step 'the AppImage (the runtime, then the squashfs)' {
        $o = [IO.File]::Create($appimage)
        try {
            foreach ($part in $runtime.FullName, $sqfs) {
                $i = [IO.File]::OpenRead($part)
                try { $i.CopyTo($o, 4MB) } finally { $i.Dispose() }
            }
        } finally { $o.Dispose() }
        $global:LASTEXITCODE = 0
    }
    Invoke-Step 'the AppImage''s check (7-Zip''s reading against what went in)' {
        python -I (Join-Path $PSScriptRoot 'check_appimage.py') --appimage $appimage --runtime $runtime.FullName `
            --sqfs $sqfs --manifest $manifest --sevenzip (Join-Path $tools '7zip\7z.exe') | Out-Host
    }
}
# 6. Setup's core tests for Linux: the test program, the repository files it reads (ours, no game data) and a script.
$tests = Join-Path $stage 'FM4ever-setup-tests'
New-Item -ItemType Directory -Force $tests | Out-Null
Copy-Item (Join-Path $setupLinux 'setup\fm4ever_setup_tests') $tests
foreach ($rel in 'content\inventory.json', 'scripts\data\model3car.py', 'scripts\data\model2car.py', 'scripts\data\arcade_cars.json',
                 'scripts\data\convert_manifest.json', 'scripts\data\disc_editions.json', 'scripts\data\jobcount_cases.json', 'scripts\data\horizon_ports.json',
                 'scripts\build\ReleaseFiles.ps1',
                 'setup\CMakeLists.txt') {
    $to = Join-Path (Join-Path $tests 'repo') $rel
    New-Item -ItemType Directory -Force (Split-Path $to) | Out-Null
    Copy-Item (Join-Path $Root $rel) $to
}
Copy-Item (Join-Path $Root 'scripts\linux\run-setup-tests.sh') $tests
if ([IO.File]::ReadAllText((Join-Path $tests 'run-setup-tests.sh')).Contains("`r")) { throw 'run-setup-tests.sh has CR line endings' }
$testsTar = Join-Path $Out 'FM4ever-linux-setup-tests.tar.gz'
Invoke-Step 'the tests package' { python -I (Join-Path $PSScriptRoot 'stage_linux_setup.py') --dir $tests --out $testsTar | Out-Host }

$size = (Get-ChildItem $dist -Recurse -File | Measure-Object Length -Sum).Sum
Write-Host ("Linux setup: {0} ({1:N0} MB before the Python), {2} ({3:N0} MB), {4}" -f $dist, ($size / 1MB), $tarball,
            ((Get-Item $tarball).Length / 1MB), $testsTar)
if (-not $NoAppImage) { Write-Host ("AppImage: {0} ({1:N0} MB)" -f $appimage, ((Get-Item $appimage).Length / 1MB)) }
