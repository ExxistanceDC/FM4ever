# Activates the portable toolchain in the current PowerShell session (5.1 or 7):
#     . .\env.ps1
# PATH is replaced (not appended) so builds only see tools from Tools\ plus Windows itself.
# Open a new shell to get your normal PATH back.
#
# Everything runs in its own script block, so dot-sourcing leaves no variables behind in the caller
# ($T once overwrote a caller's $t, and the caller's clean-up then deleted Tools\); only
# the environment variables below persist.

& { param($R)
$T = Join-Path $R 'Tools'
$lockPath = Join-Path $R 'bootstrap\toolchain.lock.json'
if (-not (Test-Path $lockPath)) { throw "Toolchain not installed: run bootstrap\Install-Toolchain.ps1" }
$lock = Get-Content $lockPath -Raw | ConvertFrom-Json

$vc = Join-Path $T "msvc\VC\Tools\MSVC\$($lock.msvc.version)"
$k  = Join-Path $T 'msvc\Windows Kits\10'
$s  = $lock.msvc.sdk

# MSVC STL/CRT + Windows SDK discovery for clang's MSVC driver (it honours INCLUDE/LIB).
$env:VCToolsInstallDir  = "$vc\"
$env:VCToolsVersion     = $lock.msvc.version
$env:WindowsSdkDir      = "$k\"
$env:WindowsSDKVersion  = "$s\"
$env:WindowsSdkBinPath  = "$k\bin\"
$env:VSCMD_VER          = 'portable'   # stops rexglue's PSReX from calling vswhere
$env:VSCMD_ARG_HOST_ARCH = 'x64'
$env:VSCMD_ARG_TGT_ARCH  = 'x64'
$env:INCLUDE = @(
    "$vc\include",
    "$k\Include\$s\ucrt", "$k\Include\$s\shared", "$k\Include\$s\um",
    "$k\Include\$s\winrt", "$k\Include\$s\cppwinrt"
) -join ';'
$env:LIB = @("$vc\lib\x64", "$k\Lib\$s\ucrt\x64", "$k\Lib\$s\um\x64") -join ';'

# Git's usr\bin is deliberately absent: its coreutils link.exe would shadow the MSVC linker.
$env:PATH = @(
    "$T\llvm\bin", "$T\cmake\bin", "$T\ninja", "$T\git\cmd", "$T\pwsh",
    "$T\dxc\bin\x64", "$T\xdvdfs", "$T\py\Scripts", "$T\gh\bin", "$T\sccache",
    "$vc\bin\Hostx64\x64", "$k\bin\$s\x64", "$k\bin\$s\x64\ucrt",
    "$env:SystemRoot\System32", "$env:SystemRoot", "$env:SystemRoot\System32\Wbem",
    "$env:SystemRoot\System32\WindowsPowerShell\v1.0"
) -join ';'

$env:CC  = 'clang'
$env:CXX = 'clang++'
$env:FM4_ROOT = $R
$env:REXSDK   = Join-Path $R 'out\sdk-install'   # rexglue find_package() without the CMake registry

# Keep git/pip/python state inside the project.
$env:GIT_CONFIG_GLOBAL = Join-Path $T 'home\.gitconfig'
$env:PIP_CACHE_DIR     = Join-Path $T 'cache\pip'
$env:PYTHONUTF8        = '1'
$env:VIRTUAL_ENV       = Join-Path $T 'py'
# GitHub CLI: its settings and login in Tools\home\gh, no update checks.
$env:GH_CONFIG_DIR          = Join-Path $T 'home\gh'
$env:GH_NO_UPDATE_NOTIFIER  = '1'

# This PC's own folders, the defaults of scripts run by hand: Tools\home\local-env.txt (never in git), NAME=value lines,
# FM4_* names only - FM4_SCRATCH (a scratch folder), FM4_FM2023 (Forza Motorsport (2023)'s install), FM4_MODEL2_ROMS /
# FM4_MODEL3_ROMS (the arcade ROM sets' folders), FM4_FM1 (the Forza Motorsport (original Xbox) disc image or its extracted
# folder, for Tokyo Circuit's builder). Without them those scripts need the folder given.
$localEnv = Join-Path $T 'home\local-env.txt'
if (Test-Path -LiteralPath $localEnv) {
    foreach ($line in [IO.File]::ReadAllLines($localEnv)) {
        if ($line -match '^\s*(FM4_[A-Z0-9_]+)\s*=\s*(.*?)\s*$') { Set-Item -LiteralPath "env:$($Matches[1])" -Value $Matches[2] }
    }
}

# The optional compile cache (Tools\sccache; the build scripts' -CompilerCache switch, scripts\build\CompilerCache.ps1):
# its objects in FM4_SCCACHE_DIR (local-env.txt; a roomy drive) or Tools\cache\sccache, at most FM4_SCCACHE_SIZE
# (default 10G, the least recently used dropped first). No settings file outside the project is read: SCCACHE_CONF
# names one in Tools\home, which need not exist. The server is a per-user process started on demand, gone after 10
# idle minutes. SCCACHE_DIRECT off: every compile is preprocessed and keyed on that text, so a changed header always
# misses (sccache's "direct mode" keys on the header files it recorded instead, and can miss a newly added one).
$env:SCCACHE_DIR        = if ($env:FM4_SCCACHE_DIR) { $env:FM4_SCCACHE_DIR } else { Join-Path $T 'cache\sccache' }
$env:SCCACHE_CACHE_SIZE = if ($env:FM4_SCCACHE_SIZE) { $env:FM4_SCCACHE_SIZE } else { '10G' }
$env:SCCACHE_CONF       = Join-Path $T 'home\sccache.toml'
$env:SCCACHE_DIRECT     = 'false'

Write-Host "FM4 toolchain: clang $($lock.llvm.version), MSVC $($lock.msvc.version), SDK $s  (root $R)"
} $PSScriptRoot
