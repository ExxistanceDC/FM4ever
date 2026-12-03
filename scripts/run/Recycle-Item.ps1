<#
.SYNOPSIS
    Moves files or folders to the Recycle Bin, for clean-ups by agents and the coordinator.
.DESCRIPTION
    Accepts only full paths inside the scratch folder (FM4_SCRATCH: env.ps1's local settings, Tools\home\local-env.txt),
    a scratch profile (data\user-*, not data\user-test), data\backups\, out\logs\, out\benchmark-runs\ or the Linux
    builds' default folders (out\linux\, out\linux-setup\). Anything else is refused, and so is the whole batch.
.EXAMPLE
    scripts\run\Recycle-Item.ps1 -Path D:\scratch\fm1conv\out59,D:\scratch\fm1conv\stage59
#>
param(
    [Parameter(Mandatory = $true)] [string[]] $Path
)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName Microsoft.VisualBasic

$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
# the scratch folder (FM4_SCRATCH, env.ps1's local settings), and the Linux builds' default folders without one
$roots = @((Join-Path $repo 'data\backups'), (Join-Path $repo 'out\logs'), (Join-Path $repo 'out\benchmark-runs'),
           (Join-Path $repo 'out\linux'), (Join-Path $repo 'out\linux-setup'))
$scratch = $env:FM4_SCRATCH
$localEnv = Join-Path $repo 'Tools\home\local-env.txt'
if (-not $scratch -and (Test-Path -LiteralPath $localEnv)) {
    # a caller without env.ps1: the same setting, read from the file
    foreach ($l in [IO.File]::ReadAllLines($localEnv)) { if ($l -match '^\s*FM4_SCRATCH\s*=\s*(.*?)\s*$') { $scratch = $Matches[1] } }
}
if ($scratch) { $roots += [IO.Path]::GetFullPath($scratch).TrimEnd('\') }

function Test-Allowed([string] $full) {
    foreach ($root in $roots) {
        if ($full.StartsWith($root + '\', [StringComparison]::OrdinalIgnoreCase)) { return $true }
    }
    $data = Join-Path $repo 'data'
    if ($full.StartsWith($data + '\', [StringComparison]::OrdinalIgnoreCase)) {
        $first = $full.Substring($data.Length + 1).Split('\')[0]
        return ($first -like 'user-*') -and ($first -ne 'user-test')
    }
    return $false
}

$items = foreach ($p in $Path) {
    if (-not [IO.Path]::IsPathRooted($p)) { throw "Not a full path: $p" }
    $full = [IO.Path]::GetFullPath($p).TrimEnd('\')
    if (-not (Test-Allowed $full)) { throw "Refused, outside the allowed folders: $full" }
    if (-not (Test-Path -LiteralPath $full)) { throw "Not found: $full" }
    $full
}

foreach ($full in $items) {
    if (Test-Path -LiteralPath $full -PathType Container) {
        [Microsoft.VisualBasic.FileIO.FileSystem]::DeleteDirectory($full, 'OnlyErrorDialogs', 'SendToRecycleBin')
    } else {
        [Microsoft.VisualBasic.FileIO.FileSystem]::DeleteFile($full, 'OnlyErrorDialogs', 'SendToRecycleBin')
    }
    "recycled $full"
}
