# Installs the portable toolchain into <root>\Tools. Windows PowerShell 5.1 compatible.
# Nothing is installed system-wide and nothing is written to the registry; Uninstall-Toolchain.ps1
# (or deleting Tools\) removes everything.
#
#   powershell -ExecutionPolicy Bypass -File bootstrap\Install-Toolchain.ps1 [-Only llvm,git] [-KeepDownloads]
#       [-DownloadDir <folder>]
#
# -DownloadDir: where archives are downloaded to instead of Tools\_downloads (a big archive of which only a few
# files are kept, kind "archive-members", need not pass through the project's drive).
[CmdletBinding()]
param(
    [string[]]$Only,
    [switch]$KeepDownloads,
    [string]$DownloadDir = ''
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$Root      = Split-Path -Parent $PSScriptRoot
$Tools     = Join-Path $Root 'Tools'
$Downloads = if ($DownloadDir) { $DownloadDir } else { Join-Path $Tools '_downloads' }
$Staging   = Join-Path $Tools '_staging'
$Manifest  = Get-Content (Join-Path $PSScriptRoot 'toolchain.json') -Raw | ConvertFrom-Json
$LockPath  = Join-Path $PSScriptRoot 'toolchain.lock.json'

New-Item -ItemType Directory -Force -Path $Tools, $Downloads | Out-Null

# lock: name -> { version, file, sha256 }
$Lock = @{}
if (Test-Path $LockPath) {
    $j = Get-Content $LockPath -Raw | ConvertFrom-Json
    foreach ($p in $j.PSObject.Properties) { $Lock[$p.Name] = $p.Value }
}

function Save-Lock {
    $ordered = [ordered]@{}
    foreach ($k in ($Lock.Keys | Sort-Object)) { $ordered[$k] = $Lock[$k] }
    # UTF-8 without BOM so Python tooling can read it too.
    [IO.File]::WriteAllText($LockPath, ($ordered | ConvertTo-Json -Depth 5), (New-Object Text.UTF8Encoding $false))
}

function Get-Archive($tool) {
    $path = Join-Path $Downloads $tool.file
    if (-not (Test-Path $path)) {
        Write-Host "  downloading $($tool.url)"
        & curl.exe -L --fail --retry 3 --silent --show-error -o "$path.part" $tool.url
        if ($LASTEXITCODE -ne 0) { throw "download failed: $($tool.name)" }
        Move-Item "$path.part" $path
    }
    $hash = (Get-FileHash -Algorithm SHA256 $path).Hash
    $prev = $Lock[$tool.name]
    if ($prev -and $prev.version -eq $tool.version -and $prev.sha256 -and $prev.sha256 -ne $hash) {
        throw "SHA-256 mismatch for $($tool.name): lock=$($prev.sha256) got=$hash"
    }
    $Lock[$tool.name] = [ordered]@{ version = $tool.version; file = $tool.file; sha256 = $hash }
    Save-Lock
    return $path
}

# Unpack into a staging dir, then move to Tools\<dest>, flattening a single top-level folder.
function Expand-Into($archive, $destName) {
    $dest = Join-Path $Tools $destName
    if (Test-Path $dest) { Remove-Item -Recurse -Force $dest }
    if (Test-Path $Staging) { Remove-Item -Recurse -Force $Staging }
    New-Item -ItemType Directory -Force -Path $Staging | Out-Null
    & tar.exe -xf $archive -C $Staging
    if ($LASTEXITCODE -ne 0) { throw "extract failed: $archive" }
    $items = @(Get-ChildItem -Force $Staging)
    if ($items.Count -eq 1 -and $items[0].PSIsContainer) {
        Move-Item $items[0].FullName $dest
        Remove-Item -Recurse -Force $Staging
    } else {
        Move-Item $Staging $dest
    }
    return $dest
}

# Point Ghidra at a JDK >= 21 and keep its settings/cache/temp inside Tools\home\ghidra.
function Set-GhidraPortable($ghidraDir) {
    $jdk = @($env:JAVA_HOME) + @(Get-ChildItem 'C:\Program Files\Java' -Directory -Filter 'jdk-*' -ErrorAction SilentlyContinue |
        Sort-Object Name -Descending | ForEach-Object FullName) |
        Where-Object { $_ -and (Test-Path (Join-Path $_ 'bin\javac.exe')) } | Select-Object -First 1
    if (-not $jdk) { Write-Warning 'No JDK found; Ghidra will prompt for one on first launch.' }
    $ghHome = (Join-Path $Tools 'home\ghidra') -replace '\\', '/'   # ($HOME is read-only in PowerShell)
    $props = Join-Path $ghidraDir 'support\launch.properties'
    $text = Get-Content $props -Raw
    if ($jdk) { $text = $text -replace '(?m)^JAVA_HOME_OVERRIDE=.*$', ('JAVA_HOME_OVERRIDE=' + ($jdk -replace '\\', '/')) }
    foreach ($d in 'settingsdir', 'cachedir', 'tempdir') {
        $name = $d -replace 'dir$', ''
        $text = $text -replace "(?m)^#?VMARGS=-Dapplication\.$d=.*$", "VMARGS=-Dapplication.$d=$ghHome/$name"
    }
    [IO.File]::WriteAllText($props, $text, (New-Object Text.UTF8Encoding $false))
}

# A tool made of single files: each fetched from url + path into Tools\<dest>\<path> (the layout
# kept, e.g. headers that include each other relatively), its SHA-256 checked against and recorded
# in the lock.
function Install-Files($tool) {
    $dest = Join-Path $Tools $tool.dest
    $prev = $Lock[$tool.name]
    $hashes = [ordered]@{}
    foreach ($f in $tool.files) {
        $out = Join-Path $dest ($f -replace '/', '\')
        New-Item -ItemType Directory -Force -Path (Split-Path $out) | Out-Null
        if (-not (Test-Path $out)) {
            Write-Host "  downloading $f"
            & curl.exe -L --fail --retry 3 --silent --show-error -o "$out.part" ($tool.url + $f)
            if ($LASTEXITCODE -ne 0) { throw "download failed: $($tool.name) $f" }
            Move-Item "$out.part" $out
        }
        $hash = (Get-FileHash -Algorithm SHA256 $out).Hash
        if ($prev -and $prev.version -eq $tool.version -and $prev.files -and $prev.files.$f -and
            $prev.files.$f -ne $hash) {
            throw "SHA-256 mismatch for $($tool.name) ${f}: lock=$($prev.files.$f) got=$hash"
        }
        $hashes[$f] = $hash
    }
    $Lock[$tool.name] = [ordered]@{ version = $tool.version; files = $hashes }
    Save-Lock
}

# A tool that is a source tree: a shallow clone of `tag` into Tools\<dest>, its commit checked
# against `commit` (no `tag`: that commit alone is fetched); Git LFS objects only for the `lfs` paths
# (the rest of the repository's LFS content - documents, images - is not fetched), their SHA-256
# checked against and recorded in the lock; with `submodules`, the submodules at the commits the
# source records (recorded in the lock). Checked out as stored (core.autocrlf off), so patches
# apply to the files as they are.
function Install-Git($tool) {
    $git = Join-Path $Tools 'git\cmd\git.exe'
    if (-not (Test-Path $git)) { throw "git must be installed before $($tool.name)" }
    $dest = Join-Path $Tools $tool.dest
    $head = if (Test-Path (Join-Path $dest '.git')) { & $git -C $dest rev-parse HEAD } else { '' }
    if ($head -ne $tool.commit) {
        if (Test-Path $dest) { Remove-Item -Recurse -Force $dest }
        $env:GIT_LFS_SKIP_SMUDGE = '1'
        try {
            if ($tool.tag) {
                Write-Host "  cloning $($tool.url) $($tool.tag)"
                & $git -c core.autocrlf=false clone -q --depth 1 --branch $tool.tag $tool.url $dest
                if ($LASTEXITCODE -ne 0) { throw "clone failed: $($tool.name)" }
            } else {
                # No release tag: the pinned commit itself, fetched alone.
                Write-Host "  fetching $($tool.url) $($tool.commit)"
                New-Item -ItemType Directory -Force -Path $dest | Out-Null
                & $git -C $dest -c init.defaultBranch=main init -q
                & $git -C $dest config core.autocrlf false
                & $git -C $dest remote add origin $tool.url
                & $git -C $dest fetch -q --depth 1 origin $tool.commit
                if ($LASTEXITCODE -ne 0) { throw "fetch failed: $($tool.name)" }
                & $git -C $dest -c advice.detachedHead=false checkout -q FETCH_HEAD
                if ($LASTEXITCODE -ne 0) { throw "checkout failed: $($tool.name)" }
            }
        } finally { Remove-Item Env:\GIT_LFS_SKIP_SMUDGE }
        & $git -C $dest config core.autocrlf false
        $head = & $git -C $dest rev-parse HEAD
        if ($head -ne $tool.commit) { throw "$($tool.name): $($tool.tag) is commit $head, expected $($tool.commit)" }
    }
    $submodules = [ordered]@{}
    if ($tool.submodules) {
        # The submodules at the commits the source records (shallow).
        & $git -C $dest -c core.autocrlf=false submodule update -q --init --depth 1
        if ($LASTEXITCODE -ne 0) { throw "submodule update failed: $($tool.name)" }
        foreach ($line in (& $git -C $dest submodule status)) {
            $parts = $line.Trim().TrimStart('-', '+', 'U') -split '\s+'
            $submodules[$parts[1]] = $parts[0]
        }
    }
    $prev = $Lock[$tool.name]
    $hashes = [ordered]@{}
    if ($tool.lfs) {
        & $git -C $dest lfs pull --include ($tool.lfs -join ',') --exclude '""'
        if ($LASTEXITCODE -ne 0) { throw "git lfs pull failed: $($tool.name)" }
        foreach ($f in $tool.lfs) {
            $hash = (Get-FileHash -Algorithm SHA256 (Join-Path $dest ($f -replace '/', '\'))).Hash
            if ($prev -and $prev.version -eq $tool.version -and $prev.files -and $prev.files.$f -and
                $prev.files.$f -ne $hash) {
                throw "SHA-256 mismatch for $($tool.name) ${f}: lock=$($prev.files.$f) got=$hash"
            }
            $hashes[$f] = $hash
        }
    }
    $Lock[$tool.name] = [ordered]@{ version = $tool.version; commit = $head; files = $hashes }
    if ($submodules.Count) { $Lock[$tool.name].submodules = $submodules }
    Save-Lock
}

# A file kept as it is downloaded (kind "download"): url -> Tools\<dest>\<file>, its SHA-256 checked
# against and recorded in the lock. For archives used as they are (the Linux build's Python, its
# symbolic links go into the Linux package straight from the archive, which Windows could not unpack).
function Install-Download($tool) {
    $dest = Join-Path $Tools $tool.dest
    New-Item -ItemType Directory -Force -Path $dest | Out-Null
    $out = Join-Path $dest $tool.file
    if (-not (Test-Path $out)) {
        Write-Host "  downloading $($tool.url)"
        & curl.exe -L --fail --retry 3 --silent --show-error -o "$out.part" $tool.url
        if ($LASTEXITCODE -ne 0) { throw "download failed: $($tool.name)" }
        Move-Item "$out.part" $out
    }
    $hash = (Get-FileHash -Algorithm SHA256 $out).Hash
    $prev = $Lock[$tool.name]
    if ($prev -and $prev.version -eq $tool.version -and $prev.sha256 -and $prev.sha256 -ne $hash) {
        throw "SHA-256 mismatch for $($tool.name): lock=$($prev.sha256) got=$hash"
    }
    $Lock[$tool.name] = [ordered]@{ version = $tool.version; file = $tool.file; sha256 = $hash }
    Save-Lock
}

# A few files of a big archive (kind "archive-members"): the archive downloaded (to -DownloadDir when given) and
# its SHA-256 checked as for "archive", then only `members` (paths below its top folder; one ending in / is a
# folder, taken whole) unpacked by archive_members.py (the venv's python) into Tools\<dest>, rebuilt whole. The
# archive is deleted afterwards unless -KeepDownloads.
function Install-ArchiveMembers($tool) {
    $archive = Get-Archive $tool
    $dest = Join-Path $Tools $tool.dest
    if (Test-Path $dest) { Remove-Item -Recurse -Force $dest }
    $py = Join-Path $Tools 'py\Scripts\python.exe'
    if (-not (Test-Path $py)) { throw "the venv (py) must be installed before $($tool.name)" }
    & $py -I (Join-Path $PSScriptRoot 'archive_members.py') $archive $dest @($tool.members)
    if ($LASTEXITCODE -ne 0) { throw "unpack failed: $($tool.name)" }
    if (-not $KeepDownloads) { Remove-Item -Force $archive }
}

# A Linux sysroot: Arch-format packages, each fetched from url + path into
# Tools\_downloads\<name>\ (':' of an epoch becomes '_' in the local name), its SHA-256 checked against
# and recorded in the lock, then unpacked by linux_sysroot.py (the venv's python and zstandard) into
# Tools\<dest>, rebuilt whole.
function Install-Sysroot($tool) {
    $dl = Join-Path $Downloads $tool.name
    New-Item -ItemType Directory -Force -Path $dl | Out-Null
    $prev = $Lock[$tool.name]
    $hashes = [ordered]@{}
    $local = @()
    foreach ($p in $tool.packages) {
        $out = Join-Path $dl ((Split-Path $p -Leaf) -replace ':', '_')
        if (-not (Test-Path $out)) {
            Write-Host "  downloading $p"
            $url = $tool.url + (($p -replace '\+', '%2B') -replace ':', '%3A')
            & curl.exe -L --fail --retry 3 --silent --show-error -o "$out.part" $url
            if ($LASTEXITCODE -ne 0) { throw "download failed: $($tool.name) $p" }
            Move-Item "$out.part" $out
        }
        $hash = (Get-FileHash -Algorithm SHA256 $out).Hash
        if ($prev -and $prev.version -eq $tool.version -and $prev.files -and $prev.files.$p -and
            $prev.files.$p -ne $hash) {
            throw "SHA-256 mismatch for $($tool.name) ${p}: lock=$($prev.files.$p) got=$hash"
        }
        $hashes[$p] = $hash
        $local += $out
    }
    $Lock[$tool.name] = [ordered]@{ version = $tool.version; files = $hashes }
    Save-Lock
    $dest = Join-Path $Tools $tool.dest
    if (Test-Path $dest) { Remove-Item -Recurse -Force $dest }
    $py = Join-Path $Tools 'py\Scripts\python.exe'
    if (-not (Test-Path $py)) { throw "the venv (py) must be installed before $($tool.name)" }
    & $py -I (Join-Path $PSScriptRoot 'linux_sysroot.py') --out $dest @local
    if ($LASTEXITCODE -ne 0) { throw "unpack failed: $($tool.name)" }
}

foreach ($tool in $Manifest.tools) {
    if ($Only -and ($Only -notcontains $tool.name)) { continue }
    if ($tool.kind -eq 'sysroot' -or $tool.kind -eq 'archive-members') { continue }  # after the venv, below
    Write-Host "== $($tool.name) $($tool.version)"
    if ($tool.kind -eq 'files') {
        Install-Files $tool
        continue
    }
    if ($tool.kind -eq 'git') {
        Install-Git $tool
        continue
    }
    if ($tool.kind -eq 'download') {
        Install-Download $tool
        continue
    }
    $archive = Get-Archive $tool
    switch ($tool.kind) {
        'archive' {
            $dest = Expand-Into $archive $tool.dest
            if ($tool.name -eq 'llvm') {
                # LLVM's own static libraries (for building against LLVM) are ~GBs we never link.
                # Keep lib\clang\<ver>\lib\windows (compiler-rt) and lib\cmake.
                Get-ChildItem -File -Filter '*.lib' (Join-Path $dest 'lib') | Remove-Item -Force
            }
            if ($tool.name -eq 'ghidra') { Set-GhidraPortable $dest }
        }
        '7zsfx' {
            $dest = Join-Path $Tools $tool.dest
            if (Test-Path $dest) { Remove-Item -Recurse -Force $dest }
            $p = Start-Process -FilePath $archive -ArgumentList "-o`"$dest`"", '-y' -Wait -PassThru -WindowStyle Hidden
            if ($p.ExitCode -ne 0) { throw "self-extract failed: $($tool.name)" }
        }
        '7z-installer' {
            # Unpack the 7-Zip installer with 7zr.exe (the standalone console build); the installer is never run.
            $dest = Join-Path $Tools $tool.dest
            $zr = Join-Path $Downloads $tool.bootstrap_file
            if (-not (Test-Path $zr)) {
                & curl.exe -L --fail --retry 3 --silent --show-error -o "$zr.part" $tool.bootstrap_url
                if ($LASTEXITCODE -ne 0) { throw "download failed: $($tool.bootstrap_url)" }
                Move-Item "$zr.part" $zr
            }
            $Lock[$tool.name].bootstrap_file = $tool.bootstrap_file
            $Lock[$tool.name].bootstrap_sha256 = (Get-FileHash -Algorithm SHA256 $zr).Hash
            Save-Lock
            New-Item -ItemType Directory -Force -Path $dest | Out-Null
            & $zr x $archive "-o$dest" -y | Out-Null
            if ($LASTEXITCODE -ne 0) { throw "7zr extract failed: $archive" }
        }
        'ghidra-ext' {
            $ext = Join-Path $Tools $tool.dest
            if (-not (Test-Path $ext)) { throw "Ghidra must be installed before $($tool.name)" }
            & tar.exe -xf $archive -C $ext
            if ($LASTEXITCODE -ne 0) { throw "extract failed: $archive" }
        }
        'script' { }
    }
}

# MSVC + Windows SDK via portable-msvc.py (writes Tools\msvc, uses Tools\downloads as scratch).
if (-not $Only -or ($Only -contains 'msvc')) {
    $m = $Manifest.msvc
    Write-Host "== msvc $($m.msvc_version) / sdk $($m.sdk_version)"
    $script = Join-Path $Downloads 'portable-msvc.py'
    if (-not (Test-Path $script)) { throw 'portable-msvc.py missing; run without -Only first' }
    Push-Location $Tools
    try {
        & python $script --accept-license --vs $m.vs --msvc-version $m.msvc_version --sdk-version $m.sdk_version --target $m.target --host $m.host
        if ($LASTEXITCODE -ne 0) { throw 'portable-msvc.py failed' }
    } finally { Pop-Location }
    $vcVer  = (Get-ChildItem (Join-Path $Tools 'msvc\VC\Tools\MSVC') | Select-Object -First 1).Name
    $sdkVer = (Get-ChildItem (Join-Path $Tools 'msvc\Windows Kits\10\Include') | Select-Object -First 1).Name
    $Lock['msvc'] = [ordered]@{ version = $vcVer; sdk = $sdkVer; vs = $m.vs }
    Save-Lock
    if (-not $KeepDownloads) { Remove-Item -Recurse -Force (Join-Path $Tools 'downloads') -ErrorAction SilentlyContinue }
}

# Python venv for our scripts.
if (-not $Only -or ($Only -contains 'py')) {
    Write-Host '== python venv'
    $py = Join-Path $Tools 'py'
    if (-not (Test-Path (Join-Path $py 'Scripts\python.exe'))) { & python -m venv $py }
    $env:PIP_CACHE_DIR = Join-Path $Tools 'cache\pip'
    & (Join-Path $py 'Scripts\python.exe') -m pip install --quiet --disable-pip-version-check @($Manifest.python_packages)
    if ($LASTEXITCODE -ne 0) { throw 'pip install failed' }
    $Lock['py'] = [ordered]@{ version = (& (Join-Path $py 'Scripts\python.exe') -c 'import sys;print(sys.version.split()[0])') }
    Save-Lock
}

# Sysroots and archive members last: their unpackers run in the venv.
foreach ($tool in $Manifest.tools) {
    if (($tool.kind -ne 'sysroot' -and $tool.kind -ne 'archive-members') -or ($Only -and ($Only -notcontains $tool.name))) { continue }
    Write-Host "== $($tool.name) $($tool.version)"
    if ($tool.kind -eq 'sysroot') { Install-Sysroot $tool } else { Install-ArchiveMembers $tool }
}

if (Test-Path $Staging) { Remove-Item -Recurse -Force $Staging }
# (never a -DownloadDir folder: it is the caller's)
if (-not $KeepDownloads -and -not $Only -and -not $DownloadDir) {
    Get-ChildItem $Downloads | Where-Object Name -ne 'portable-msvc.py' | Remove-Item -Recurse -Force
}
Write-Host 'Toolchain install complete.'
