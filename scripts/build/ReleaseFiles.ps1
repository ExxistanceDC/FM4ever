# What a FM4ever release is made of, dot-sourced by the release scripts and the Linux build,
# so all of them use one list.
# Windows PowerShell 5.1.

# Copies a release's files from a build tree into $Dist (which exists and is empty).
#   -NoRuntimeDlls   without the VC++ runtime DLLs (the sandbox shows what a PC without them does)
#   -PlayerSettings  fm4.toml as the player's config alone (the end-user flavour); otherwise with the
#                    development build's diagnostics on top
#   -License         with LICENSE.md
function Copy-ReleaseFiles {
    param(
        [Parameter(Mandatory)][string]$Root,
        [Parameter(Mandatory)][string]$Build,
        [Parameter(Mandatory)][string]$Dist,
        [switch]$NoRuntimeDlls,
        [switch]$PlayerSettings,
        [switch]$License
    )
    # No game code: setup builds fm4_game.dll and the two facade DLLs on the player's PC with what
    # is in gamebuild\ (its work\ folder, a build of the dev tree's own, stays out).
    # No nvngx_dlss.dll: FM4ever ships no DLSS runtime; the player adds their own in setup.
    # Streamline's MIT parts built from source ship; NVIDIA's frame-generation files do not
    # (the player's, through setup).
    # pipeline-keys.fm4pkey: the shader combinations the game compiles ahead, hashes and state bits only (no
    # microcode); in the program folder so an update replaces it. Without it the game works as before.
    # paint-names.tsv: our own list of maker paint names for the car colour screen (scripts\data\paint_names.py),
    # no game data; in every package since 0.7.5: the colour screen's line reads it.
    # The layout (fm4setup::BinFolder, setup\core\include\fm4setup\install_layout.h): beside the exes only what
    # Windows loads with them before FM4ever's code runs (rexruntime.dll; the VC++ runtime below), the settings and
    # the notices; everything else in bin\, where the build tree has it too.
    # Unreleased features never go into a package, a sandbox copy included: a tree configured with
    # FM4EVER_UNRELEASED=ON is refused, and so is an exe that says it was built so.
    foreach ($problem in (Get-UnreleasedBuildProblems -Build $Build)) { throw $problem }
    $files = 'FM4ever-Setup.exe', 'FM4ever.exe', 'rexruntime.dll', 'THIRD-PARTY-NOTICES.txt'
    $binFiles = 'inventory.json', 'rexgpu-xenos.dll',
                'amd_fidelityfx_loader_dx12.dll', 'amd_fidelityfx_upscaler_dx12.dll', 'amd_fidelityfx_framegeneration_dx12.dll',
                'sl.interposer.dll', 'sl.common.dll', 'sl.reflex.dll', 'sl.pcl.dll', 'pipeline-keys.fm4pkey', 'paint-names.tsv'
    foreach ($f in $files) {
        $src = Join-Path $Build $f
        if (Test-Path $src) { Copy-Item $src $Dist } else { Write-Output "  (not in the build: $f)" }
    }
    $binDist = Join-Path $Dist 'bin'
    New-Item -ItemType Directory -Force $binDist | Out-Null
    foreach ($f in $binFiles) {
        $src = Join-Path (Join-Path $Build 'bin') $f
        if (Test-Path $src) { Copy-Item $src $binDist } else { Write-Output "  (not in the build: bin\$f)" }
    }
    # Setup's own folders: the game-code kit, the car converter's Python and scripts.
    foreach ($d in 'gamebuild', 'python', 'convert') {
        $src = Join-Path $Build $d
        if (-not (Test-Path $src)) { Write-Output "  (not in the build: $d\)"; continue }
        Copy-Item $src (Join-Path $Dist $d) -Recurse
        $work = Join-Path (Join-Path $Dist $d) 'work'
        if ($d -eq 'gamebuild' -and (Test-Path $work)) { Remove-Item -LiteralPath $work -Recurse -Force }
    }
    Copy-ReleaseBenchmark -Root $Root -Dist $Dist
    Copy-ReleaseArt -Root $Root -Dist $Dist
    # The Steam library's pictures for setup's "Add to Steam" (setup\core\include\fm4setup\steam_shortcuts.h
    # SteamArtFolder: art\steam\ on Windows, where the Linux package has art\linux\steam\): the player's, from
    # data\art\steam\, those that are there.
    foreach ($s in 'portrait.png', 'wide.png', 'hero.png', 'logo.png') {
        $from = Join-Path $Root "data\art\steam\$s"
        if (-not (Test-Path $from)) { Write-Output "  (no Steam picture: $from)"; continue }
        New-Item -ItemType Directory -Force (Join-Path $Dist 'art\steam') | Out-Null
        Copy-Item $from (Join-Path $Dist "art\steam\$s")
    }
    # fm4.toml: the player's config (fm4\config\runtime.toml, its comments written for players; it already
    # sets fm4_wide_art_dir = "art") with the development build's diagnostics on top - the settings of
    # fm4\config\runtime.dev.toml that name no folder (its paths are the dev tree's), taking the place of the
    # player file's line for the same key, the others added at the end - without runtime.dev.toml's comments,
    # which are notes for developers (no internal notes in what a player can open). Read from the
    # sources, not out\fm4\fm4.toml, so a running scripted session's temporary settings never reach a package (an
    # agent's run once shipped movie autoskip and audio_mute).
    # The end-user flavour (-PlayerSettings) takes the player's config as it is.
    $keyLine = '^\s*([A-Za-z0-9_]+)\s*='
    $devLines = [ordered]@{}
    if (-not $PlayerSettings) {
        foreach ($l in [IO.File]::ReadAllLines((Join-Path $Root 'fm4\config\runtime.dev.toml'))) {
            if ($l -match $keyLine -and $l -notmatch '@ROOT@') { $devLines[$Matches[1]] = $l.Trim() }
        }
    }
    $used = @{}
    $toml = foreach ($l in [IO.File]::ReadAllLines((Join-Path $Root 'fm4\config\runtime.toml'))) {
        if ($l -match $keyLine -and $devLines.Contains($Matches[1])) { $used[$Matches[1]] = $true; $devLines[$Matches[1]] } else { $l }
    }
    $extra = @($devLines.Keys | Where-Object { -not $used.ContainsKey($_) } | ForEach-Object { $devLines[$_] })
    # Every package, a sandbox copy or a release, in either flavour, checks its game code at start; only
    # the development tree goes without it, whose fm4.toml comes from scripts\run\Write-RuntimeConfig.ps1.
    $toml = @($toml) + @('', '# --- Game code -------------------------------------------------------------------------',
                         '# At each start the game checks that its game code was made for this version; if not, it stops and',
                         '# offers to open setup, which makes it. false turns the check off, if the message ever comes up when',
                         '# setup has just finished.',
                         'fm4_require_game_stamp = true')
    if ($extra.Count) {
        $toml = @($toml) + @('', '# --- Development build -----------------------------------------------------------------',
                             '# Extra timing reports in the log and frame captures (F10), to help when reporting a problem.') + $extra
    }
    [IO.File]::WriteAllText((Join-Path $Dist 'fm4.toml'), ((@($toml) -join "`n").TrimEnd("`n") + "`n"), (New-Object Text.UTF8Encoding $false))

    if (-not $NoRuntimeDlls) {
        # The VC++ runtime, app-local (Microsoft allows app-local copies of the redistributable DLLs).
        $crt = Get-ChildItem (Join-Path $Root 'Tools\msvc\VC') -Recurse -Filter 'vcruntime140.dll' |
               Where-Object { $_.FullName -match '\\x64\\' } | Select-Object -First 1
        if ($crt) {
            foreach ($d in 'vcruntime140.dll', 'vcruntime140_1.dll', 'msvcp140.dll', 'msvcp140_atomic_wait.dll') {
                $p = Join-Path $crt.DirectoryName $d
                if (Test-Path $p) { Copy-Item $p $Dist } else { Write-Output "  (no $d next to $($crt.FullName))" }
            }
        } else { Write-Output '  (no VC++ runtime DLLs found under Tools\msvc: the dist relies on the sandbox having them)' }
    }
    if ($License) { Copy-Item (Join-Path $Root 'LICENSE.md') $Dist }
}

# The unreleased features (fm4\CMakeLists.txt FM4EVER_UNRELEASED): an exe built with them logs this text
# at start, so it is in the exe's bytes; no package may hold it.
$UnreleasedNeedle = 'FM4EVER_UNRELEASED_BUILD'

# Why an exe (its bytes) is an unreleased build: one line, or nothing.
function Get-UnreleasedExeProblem {
    param([Parameter(Mandatory)][string]$Exe)
    if (-not (Test-Path -LiteralPath $Exe)) { return }
    $text = [Text.Encoding]::GetEncoding(28591).GetString([IO.File]::ReadAllBytes($Exe))
    if ($text.IndexOf($UnreleasedNeedle, [StringComparison]::Ordinal) -ge 0) {
        "$Exe was built with the unreleased features (FM4EVER_UNRELEASED=ON): not for any package"
    }
}

# Why a build tree may not be packaged for its unreleased features: its CMake cache's FM4EVER_UNRELEASED, then its
# FM4ever.exe's bytes. Rebuild it with -DFM4EVER_UNRELEASED=OFF first. Also refused: a tree that builds one CPU level
# of the game code (FM4_GAME_LEVELS host).
function Get-UnreleasedBuildProblems {
    param([Parameter(Mandatory)][string]$Build)
    $cache = Join-Path $Build 'CMakeCache.txt'
    if (Test-Path -LiteralPath $cache) {
        $m = [regex]::Match([IO.File]::ReadAllText($cache), '(?m)^FM4EVER_UNRELEASED:BOOL=(\w+)')
        if ($m.Success -and $m.Groups[1].Value -match '^(ON|TRUE|YES|Y|1)$') {
            "$Build is configured with the unreleased features (FM4EVER_UNRELEASED=$($m.Groups[1].Value)): packages are built " +
                "without them - cmake -DFM4EVER_UNRELEASED=OFF $Build, build, package, then ON again for the development copy"
        }
    }
    Get-UnreleasedExeProblem -Exe (Join-Path $Build 'FM4ever.exe')
    # A tree that builds one CPU level of the game code (FM4_GAME_LEVELS host) has no kit of its own
    if (Test-Path -LiteralPath $cache) {
        $l = [regex]::Match([IO.File]::ReadAllText($cache), '(?m)^FM4_GAME_LEVELS:STRING=(\w*)')
        if ($l.Success -and $l.Groups[1].Value -ne 'both') {
            "$Build builds one CPU level of the game code (FM4_GAME_LEVELS=$($l.Groups[1].Value)): packages need both - " +
                "cmake -DFM4_GAME_LEVELS=both $Build and build first"
        }
    }
}

# Why a game-code kit's expected.json can't go into a package: it lacks a CPU level (a Steam Deck test's,
# Build-LinuxSetup.ps1 -KitLevel). One line, or nothing.
function Get-KitLevelProblem {
    param([Parameter(Mandatory)][string]$Expected)
    if (-not (Test-Path -LiteralPath $Expected)) { return "no $Expected" }
    $levels = @(([IO.File]::ReadAllText($Expected) | ConvertFrom-Json).PSObject.Properties.Name)
    foreach ($want in 'x86-64-v2', 'x86-64-v3') {
        if ($levels -notcontains $want) { return "$Expected has no $want hashes (built for one CPU level): not for any package" }
    }
}

# Every release must hold these (paths inside the program folder, forward slashes).
$ReleaseRequiredFiles = 'FM4ever.exe', 'FM4ever-Setup.exe', 'fm4.toml', 'rexruntime.dll',
    'vcruntime140.dll', 'vcruntime140_1.dll', 'msvcp140.dll', 'msvcp140_atomic_wait.dll',
    'THIRD-PARTY-NOTICES.txt', 'LICENSE.md', 'bin/inventory.json', 'bin/paint-names.tsv', 'bin/rexgpu-xenos.dll',
    'bin/amd_fidelityfx_loader_dx12.dll', 'bin/amd_fidelityfx_upscaler_dx12.dll', 'bin/amd_fidelityfx_framegeneration_dx12.dll',
    'bin/sl.interposer.dll', 'bin/sl.common.dll', 'bin/sl.reflex.dll', 'bin/sl.pcl.dll',
    'gamebuild/expected.json', 'convert/scripts/data/fzip.py', 'convert/scripts/data/fm4native.dll'

# The only files a release has at the top of the program folder: the exes, what Windows loads with them before any of
# FM4ever's code runs (rexruntime.dll, the VC++ runtime: their imports, so they stay beside them), the settings and the
# notices. Anything else goes in bin\ (or a folder of its own); the release check refuses a release that has more here.
$ReleaseRootFiles = 'FM4ever.exe', 'FM4ever-Setup.exe', 'rexruntime.dll', 'vcruntime140.dll', 'vcruntime140_1.dll', 'msvcp140.dll',
    'msvcp140_atomic_wait.dll', 'fm4.toml', 'LICENSE.md', 'THIRD-PARTY-NOTICES.txt'

# The Linux release's (scripts\build\linux\Build-LinuxSetup.ps1's program folder): every one must be there, and
# only these are at the top (the runtime and the GPU plugin beside FM4ever, where its run path finds them).
$ReleaseRequiredFilesLinux = 'FM4ever', 'FM4ever-Setup', 'fm4.toml', 'librexruntime.so', 'librexgpu-xenos.so', 'fm4ever.sh',
    'THIRD-PARTY-NOTICES.txt', 'LICENSE.md', 'bin/inventory.json', 'bin/paint-names.tsv', 'gamebuild/expected.json', 'gamebuild/version.txt',
    'gamebuild/bin/clang', 'gamebuild/bin/lld', 'gamebuild/bin/rexglue', 'convert/scripts/data/fzip.py',
    'convert/scripts/data/fm4native.so', 'python/bin/python3'
$ReleaseRootFilesLinux = 'FM4ever', 'FM4ever-Setup', 'librexruntime.so', 'librexgpu-xenos.so', 'fm4ever.sh', 'fm4.toml',
    'LICENSE.md', 'THIRD-PARTY-NOTICES.txt'

# The Linux release's file names (setup\core\src\update_check.cpp ReleaseAssetNamesFor: the zip and the list; the
# AppImage, which a new player opens).
function ReleaseAssetNamesLinux {
    param([Parameter(Mandatory)][string]$Version)
    [pscustomobject]@{ Zip = "FM4ever-$Version-linux.zip"; List = 'release-linux.json'; AppImage = 'FM4ever-Setup-x86_64.AppImage' }
}

# Why the Linux program folder's two programs may not go in a release of this version (none: they may). ELF
# files have no version resource: FM4ever says its version in FM4EVER-GAME-INFO, setup in FM4EVER-SETUP-VERSION;
# setup holds the one key and no test marker (Get-SetupExeProblems); FM4ever no unreleased features.
function Get-LinuxProgramProblems {
    param([Parameter(Mandatory)][string]$Folder, [Parameter(Mandatory)][string]$Version, [Parameter(Mandatory)][string]$Root)
    $game = Join-Path $Folder 'FM4ever'
    $setup = Join-Path $Folder 'FM4ever-Setup'
    $gameText = [Text.Encoding]::GetEncoding(28591).GetString([IO.File]::ReadAllBytes($game))
    $m = [regex]::Match($gameText, 'FM4EVER-GAME-INFO:version=([0-9.]+);')
    if (-not $m.Success) { "Linux FM4ever has no FM4EVER-GAME-INFO: rebuild it" }
    elseif ($m.Groups[1].Value -ne $Version) { "Linux FM4ever is version $($m.Groups[1].Value), FM4EVER_VERSION says ${Version}: rebuild it" }
    $setupText = [Text.Encoding]::GetEncoding(28591).GetString([IO.File]::ReadAllBytes($setup))
    $s = [regex]::Match($setupText, 'FM4EVER-SETUP-VERSION:([0-9.]*);')
    if (-not $s.Success) { "Linux FM4ever-Setup has no FM4EVER-SETUP-VERSION: rebuild it" }
    elseif ($s.Groups[1].Value -ne $Version) { "Linux FM4ever-Setup is version $($s.Groups[1].Value), FM4EVER_VERSION says ${Version}: rebuild it" }
    foreach ($p in (Get-SetupExeProblems -Exe $setup -Root $Root)) { "Linux: $p" }
    $u = Get-UnreleasedExeProblem -Exe $game
    if ($u) { "Linux: $u" }
    $k = Get-KitLevelProblem -Expected (Join-Path $Folder 'gamebuild\expected.json')
    if ($k) { "Linux: $k" }
}

# The pipeline key list: optional, as the game works without it, so not a required file. The release scripts
# say when it is missing, or when its stamp is not this build's (a stamp change drops every key).
$ReleasePipelineKeyList = 'bin/pipeline-keys.fm4pkey'
# Printed beside the list's line: a new track, car pack or homespace needs its keys in the list before it ships.
$ReleasePipelineKeyListReminder = 'A new track, car pack or homespace in this release? Its pipeline keys go into the list first (Each release).'

# Setup builds these on the player's PC (setup\core\include\fm4setup\gamebuild.h), into bin\: never in a release's
# list, and the update must not delete them as "no longer shipped". The names, as release.json's built_by_setup
# carries them (setup checks them against its own kGameModules, by name).
$ReleaseBuiltBySetup = 'fm4_game.dll', 'fm4_XMediaFacade_default.dll', 'fm4_SpeechFacade_default.dll'
# The Linux release's: the same three as shared objects, beside FM4ever (fm4setup::GameCodeFolder).
$ReleaseBuiltBySetupLinux = 'fm4_game.so', 'fm4_XMediaFacade_default.so', 'fm4_SpeechFacade_default.so'

# The design's "never touched" table: a release's list may
# not name these. Matched without regard to case, on the path inside the program folder. The game code and its
# stamp in bin\, and where an install from before bin\ (0.4.12 and older) has them, at the top: the new setup moves
# those into bin\ (MoveFlatGameCode), so the old names stay protected. Linux: its game code at the top, and the AppImage
# copy's own list (bin/program-files.txt, fm4setup/program_copy.h).
$ReleaseProtectedFiles = @('fm4.user.toml', 'fm4.user.toml.bak', 'fm4.toml.old', 'portable.txt', 'fm4-run.log', 'imgui.ini',
    'nvngx_dlss.dll', 'fm4_setup.txt', 'bin/gamecode.stamp', 'bin/fm4_game.dll', 'bin/fm4_XMediaFacade_default.dll',
    'bin/fm4_SpeechFacade_default.dll', 'gamecode.stamp', 'bin/program-files.txt') + $ReleaseBuiltBySetup + $ReleaseBuiltBySetupLinux

# What a pipeline key list's header says against this source tree's stamp (the key list's writer, the same
# rule as renderer\exec\pipeline_store.cpp ReadKeyFile: magic FM4PKEY, format 1, key size 88, the translator's
# modification version, the key derivation version). A list of another stamp gives the game no keys at all.
# Returns an object: Ok, Keys, Stamp, Want, Problem (empty when Ok).
function Get-PipelineKeyListCheck {
    param([Parameter(Mandatory)][string]$Root, [Parameter(Mandatory)][AllowEmptyCollection()][byte[]]$Bytes)
    $dxbc = [IO.File]::ReadAllText((Join-Path $Root 'sdk\rexglue-sdk\include\rex\graphics\pipeline\shader\dxbc_translator.h'))
    $pipelines = [IO.File]::ReadAllText((Join-Path $Root 'renderer\exec\pipelines.h'))
    $m = [regex]::Match($dxbc, 'kVersion\s*=\s*(0x[0-9A-Fa-f]+|\d+)')
    $d = [regex]::Match($pipelines, 'kKeyDerivationVersion\s*=\s*(\d+)')
    if (-not $m.Success -or -not $d.Success) { throw 'cannot read the pipeline key stamp from the source tree' }
    $wantMod = [Convert]::ToUInt32($m.Groups[1].Value.Replace('0x', ''), $(if ($m.Groups[1].Value.StartsWith('0x')) { 16 } else { 10 }))
    $wantDeriv = [uint32]$d.Groups[1].Value
    $r = [pscustomobject]@{ Ok = $false; Keys = 0; Stamp = ''; Want = ('0x{0:x},{1}' -f $wantMod, $wantDeriv); Problem = '' }
    $magic = [Text.Encoding]::ASCII.GetBytes("FM4PKEY`0")
    $isKeyFile = $Bytes.Length -ge 32
    for ($i = 0; $isKeyFile -and $i -lt 8; $i++) { if ($Bytes[$i] -ne $magic[$i]) { $isKeyFile = $false } }
    if (-not $isKeyFile) { $r.Problem = 'it is not a pipeline key list'; return $r }
    $format = [BitConverter]::ToUInt32($Bytes, 8)
    $size = [BitConverter]::ToUInt32($Bytes, 12)
    $mod = [BitConverter]::ToUInt32($Bytes, 16)
    $deriv = [BitConverter]::ToUInt32($Bytes, 20)
    $r.Stamp = '0x{0:x},{1}' -f $mod, $deriv
    $r.Keys = [int][Math]::Floor(($Bytes.Length - 32) / 96)
    if ($format -ne 1 -or $size -ne 88) { $r.Problem = "format $format, key size $size (this build reads format 1, key size 88)"; return $r }
    if ($mod -ne $wantMod -or $deriv -ne $wantDeriv) {
        $r.Problem = "its stamp is $($r.Stamp), this build's is $($r.Want): the game reads none of its keys (refresh it, Each release)"
        return $r
    }
    $r.Ok = $true
    $r
}
$ReleaseProtectedFolders = 'game', 'update', 'user', 'cache', 'logs', 'backups', 'dlss', 'screenshots', 'benchmarks',
    'arcade', 'gamebuild/work', 'fm4_installed', 'fm4_convert', '.fm4update', 'optional content'
# Anywhere in the folder, by file name: what setup leaves mid-way, the signing key, NVIDIA's files the player
# brings, the prompt picture that holds the game's own backdrop, development-only tools. The core has
# the same tables (setup\core\src\release_update.cpp, ReleasePathProblem), and a core test compares them.
$ReleaseProtectedPatterns = '*.new', '*.fm4old', '*.fm4key', 'nvngx_dlss.dll', 'nvngx_dlssg.dll', 'sl.dlss_g.dll', 'loading.png', 'fpk.exe',
    'fm4ever_release_sign.exe', 'fm4ever_update_tool.exe'

# The reason a path may not be in a release's list, or $null. Forward slashes.
function Get-ReleaseProtectedReason {
    param([Parameter(Mandatory)][string]$Path)
    $p = $Path.ToLowerInvariant()
    foreach ($f in $ReleaseProtectedFiles) { if ($p -eq $f.ToLowerInvariant()) { return "the protected file $f" } }
    foreach ($d in $ReleaseProtectedFolders) {
        $l = $d.ToLowerInvariant()
        if ($p -eq $l -or $p.StartsWith("$l/")) { return "in the protected folder $d/" }
    }
    $name = ($p -split '/')[-1]
    foreach ($w in $ReleaseProtectedPatterns) { if ($name -like $w) { return "the protected name $w" } }
    return $null
}

# Release check: what must not appear in any file of a release: the project root's folder names,
# the Windows user name, and this PC's own folders of env.ps1's local settings (FM4_SCRATCH, FM4_FM2023,
# FM4_MODEL2_ROMS, FM4_MODEL3_ROMS): each one, and the top folder of its drive, with either slash.
function Get-PathLeakNeedles {
    param([Parameter(Mandatory)][string]$Root)
    $own = foreach ($name in 'FM4_SCRATCH', 'FM4_FM2023', 'FM4_MODEL2_ROMS', 'FM4_MODEL3_ROMS') {
        $value = [Environment]::GetEnvironmentVariable($name)
        if ($value -match '^([A-Za-z]:)[\\/]+([^\\/]+)') {
            foreach ($folder in @($value.TrimEnd('\', '/'), "$($Matches[1])\$($Matches[2])")) { $folder; $folder -replace '\\', '/' }
        }
    }
    @(((Split-Path -NoQualifier $Root) -split '[\\/]') | Where-Object { $_.Length -ge 4 }) + @($env:USERNAME) + @($own) |
        Where-Object { $_ } | Select-Object -Unique
}

# The needles of $Needles in these bytes, as bytes (ASCII and UTF-16), case-insensitive.
function Find-PathLeaksInBytes {
    param([Parameter(Mandatory)][AllowEmptyCollection()][byte[]]$Bytes, [Parameter(Mandatory)][string[]]$Needles)
    $text = [Text.Encoding]::GetEncoding(28591).GetString($Bytes)
    Find-PathLeaksInText $text $Needles
}

function Find-PathLeaksInText {
    param([Parameter(Mandatory)][AllowEmptyString()][string]$Text, [Parameter(Mandatory)][string[]]$Needles)
    foreach ($n in $Needles) {
        $wide = (($n.ToCharArray() | ForEach-Object { "$_`0" }) -join '')
        if ($Text.IndexOf($n, [StringComparison]::OrdinalIgnoreCase) -ge 0 -or
            $Text.IndexOf($wide, [StringComparison]::OrdinalIgnoreCase) -ge 0) {
            $n
        }
    }
}

# The problems of a release's notes (what the player sees as "What's new"): up to 20 plain lines, no
# development notes - no to-do numbers, script or file names, setting or code names, paths. Empty when fine.
function Get-ReleaseNoteProblems {
    param([Parameter(Mandatory)][AllowEmptyCollection()][string[]]$Lines, [Parameter(Mandatory)][string]$Root)
    if ($Lines.Count -eq 0) { "notes: there are none (a release says what's new)" }
    if ($Lines.Count -gt 20) { "notes: $($Lines.Count) lines, at most 20" }
    $rules = @(
        @('(?i)\bto-?\s?dos?\b', 'a to-do'),
        @('#\s?(?!0)\d+', 'a to-do number'),   # "#008 Aston Martin DBR9" is a race car's number: a to-do number has no leading zero
        @('(?i)\b[\w.-]+\.(ps1|psm1|py|pyc|cpp|cc|c|h|hpp|cmake|sh|bat|cmd|toml|ini|md|pdb|lib)\b', 'a script or file name'),
        @('\b(New|Test|Run|Show|Get|Set|Build|Apply|Install|Uninstall|Bench)-[A-Z]\w*', 'a script name'),
        @('\b[A-Za-z][A-Za-z0-9]*_[A-Za-z0-9_]+\b', 'a setting or code name'),
        @('[A-Za-z0-9_]\\[A-Za-z0-9_]', 'a Windows path'),
        @('(?i)\b(scripts|docs|setup|fm4|out)/\w', 'a project path')
    )
    # The settings' own names, where they have no underscore for the rule above to see.
    $keys = foreach ($toml in 'runtime.toml', 'runtime.dev.toml') {
        foreach ($l in [IO.File]::ReadAllLines((Join-Path $Root "fm4\config\$toml"))) {
            if ($l -match '^\s*([A-Za-z][A-Za-z0-9]{3,})\s*=') { $Matches[1] }
        }
    }
    $n = 0
    foreach ($whole in $Lines) {
        $n++
        # NVIDIA's files, which the player adds themselves: names a player has to know.
        $line = $whole -replace '\b(nvngx_dlss|nvngx_dlssg|sl\.dlss_g)\.dll\b', ''
        foreach ($r in $rules) {
            if ($line -match $r[0]) { "notes line ${n}: $($r[1]) ('$($Matches[0])'): $line" }
        }
        foreach ($k in ($keys | Select-Object -Unique)) {
            if ($line -cmatch "\b$([regex]::Escape($k))\b") { "notes line ${n}: a setting name ('$k'): $line" }
        }
    }
}

# Why this FM4ever-Setup.exe may not go in a release (none: it may). A real setup holds the one key of
# setup\CMakeLists.txt, labelled in the exe, and not the marker of a test build (FM4EVER_SETUP_UPDATE_TEST).
function Get-SetupExeProblems {
    param([Parameter(Mandatory)][string]$Exe, [Parameter(Mandatory)][string]$Root)
    $text = [Text.Encoding]::GetEncoding(28591).GetString([IO.File]::ReadAllBytes($Exe))
    if ($text.Contains('FM4EVER-UPDATE-TEST-BUILD')) { 'FM4ever-Setup.exe is a test build: it holds the test marker' }
    $want = [regex]::Match([IO.File]::ReadAllText((Join-Path $Root 'setup\CMakeLists.txt')), '(?m)^\s*set\(FM4EVER_RELEASE_PUBLIC_KEY\s+"([0-9a-f]{64})"\)')
    if (-not $want.Success) { throw 'no FM4EVER_RELEASE_PUBLIC_KEY line in setup\CMakeLists.txt' }
    $keys = @([regex]::Matches($text, 'FM4EVER-RELEASE-KEY:([0-9a-f]{64})') | ForEach-Object { $_.Groups[1].Value } | Select-Object -Unique)
    if ($keys.Count -eq 0) { 'FM4ever-Setup.exe holds no release key: rebuild it' }
    foreach ($k in $keys) {
        if ($k -ne $want.Groups[1].Value) { "FM4ever-Setup.exe holds the key $k, which is not the one in setup\CMakeLists.txt" }
    }
}

# Lower-case hex SHA-256 of a file.
function Get-Sha256Hex {
    param([Parameter(Mandatory)][string]$Path)
    $sha = [Security.Cryptography.SHA256]::Create()
    $in = [IO.File]::OpenRead($Path)
    try { ConvertTo-HexString $sha.ComputeHash($in) } finally { $in.Dispose(); $sha.Dispose() }
}

function ConvertTo-HexString {
    param([Parameter(Mandatory)][byte[]]$Bytes)
    [BitConverter]::ToString($Bytes).Replace('-', '').ToLowerInvariant()
}

# FM4ever's one version: FM4EVER_VERSION in fm4\CMakeLists.txt.
function Get-Fm4everVersion {
    param([Parameter(Mandatory)][string]$Root)
    $m = [regex]::Match([IO.File]::ReadAllText((Join-Path $Root 'fm4\CMakeLists.txt')), '(?m)^\s*set\(FM4EVER_VERSION\s+([0-9.]+)\s*\)')
    if (-not $m.Success) { throw 'no FM4EVER_VERSION in fm4\CMakeLists.txt' }
    $m.Groups[1].Value
}

# The signing tool (the CMake target fm4ever_release_sign).
function Get-ReleaseSignTool {
    param([Parameter(Mandatory)][string]$Root, [string]$Tool)
    if (-not $Tool) { $Tool = Join-Path $Root 'out\fm4\setup\fm4ever_release_sign.exe' }
    if (-not (Test-Path -LiteralPath $Tool)) { throw "no $Tool`: build the target fm4ever_release_sign first" }
    $Tool
}

# PC GRAPHICS > RUN BENCHMARK's replay, the one the port ships (amalfi-stock,
# stock cars only), in $Dist\benchmark next to the exe (fm4_benchmark_replays'
# default); without it the row is hidden (on the Deck again, the Linux package
# had no copy). The Windows release's and the Linux package's, one copy.
function Copy-ReleaseBenchmark {
    param([Parameter(Mandatory)][string]$Root, [Parameter(Mandatory)][string]$Dist)
    $bench = Join-Path $Root 'data\benchmark\amalfi-stock'
    if (Test-Path $bench) {
        New-Item -ItemType Directory -Force (Join-Path $Dist 'benchmark') | Out-Null
        Copy-Item $bench (Join-Path $Dist 'benchmark\amalfi-stock') -Recurse
    } else { Write-Output "  (no benchmark replay: $bench)" }
}

# FM4ever's artwork into $Dist\art: the Windows release's (Copy-ReleaseFiles) and the Linux package's
# (scripts\build\linux\Build-LinuxSetup.ps1), one list.
function Copy-ReleaseArt {
    param([Parameter(Mandatory)][string]$Root, [Parameter(Mandatory)][string]$Dist)
    # FM4ever's artwork ships: the wide menu pictures and the FM4ever logos
    # the game loads (fm4\src\gpu\wide_art.cpp's kOriginals), in art\ next
    # to the exe; fm4.toml points fm4_wide_art_dir at it. Only the files
    # the game reads, not data\art\ultrawide's work files and originals.
    $artSrc = Join-Path $Root 'data\art\ultrawide'
    $artFiles = 'mode-select-background-32x9-5120x1440.png', 'fm-logo-screen-32x9-5120x1440.png',
                'title\title-panel1-black-4-wide.png', 'title\title-panel2-458-front-wide_matched.png',
                'title\title-panel3-458-rear-wide_matched.png', 'title\title-panel4-458-headlight-wide_matched.png',
                'title\title-panel5-458-wheel-wide_matched.png', 'title\title-panel6-458-engine-wide_edit_matched.png',
                'title\title-logo-fm4ever.png', 'header\header-logo-fm4ever.png'
    # The achievement pop-up's optional files (fm4\src\app\achievement_toast.cpp): the player's
    # badge logo and sound, shipped when they exist (without them the pop-up draws its X and is silent).
    $optionalArt = 'achievement\badge-logo.png', 'achievement\unlock.wav'
    $artFiles = @($artFiles) + $optionalArt
    foreach ($a in $artFiles) {
        $from = Join-Path $artSrc $a
        if (-not (Test-Path $from)) {
            if ($optionalArt -notcontains $a) { Write-Output "  (missing art: $from)" }
            continue
        }
        $to = Join-Path (Join-Path $Dist 'art') $a
        New-Item -ItemType Directory -Force (Split-Path $to) | Out-Null
        Copy-Item $from $to
    }
    # The controller prompts and pad pictures per style: FM4ever's own, so they
    # ship - all but loading.png, which holds the game's own backdrop and is put
    # together by setup from the player's files (scripts\data\prompt_pictures.py).
    # The keyboard's cap library (--library): its atlas and the index keycaps.txt.
    $promptSrc = Join-Path $artSrc 'prompts'
    if (Test-Path $promptSrc) {
        Get-ChildItem $promptSrc -Recurse -File | Where-Object {
            ($_.Extension -eq '.png' -and $_.Name -ne 'loading.png') -or $_.Name -eq 'keycaps.txt'
        } | ForEach-Object {
            $to = Join-Path (Join-Path $Dist 'art\prompts') $_.FullName.Substring($promptSrc.Length + 1)
            New-Item -ItemType Directory -Force (Split-Path $to) | Out-Null
            Copy-Item $_.FullName $to
        }
    } else { Write-Output "  (no controller prompts: $promptSrc)" }
}
