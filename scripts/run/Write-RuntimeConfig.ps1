# Writes fm4.toml next to the built executable (the two configs):
#   the development tree (default): fm4\config\runtime.toml, the player's config, with
#     fm4\config\runtime.dev.toml over it - a key the dev file sets replaces the player file's line,
#     the dev file's lines (and comments) go at the end - and @ROOT@ -> the project root;
#   -EndUser: fm4\config\runtime.toml alone, as an end-user build ships it.
#   powershell -ExecutionPolicy Bypass -File scripts\run\Write-RuntimeConfig.ps1 [-BuildDir out\fm4] [-EndUser]
[CmdletBinding()]
param([string]$BuildDir = 'out\fm4', [switch]$EndUser)
$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$player = [IO.File]::ReadAllText((Join-Path $Root 'fm4\config\runtime.toml')) -replace "`r`n", "`n"
$keyOf = { param($line) if ($line -match '^\s*([A-Za-z_][A-Za-z0-9_.]*)\s*=') { $Matches[1] } else { $null } }
if ($EndUser) {
    $text = $player
} else {
    $dev = [IO.File]::ReadAllText((Join-Path $Root 'fm4\config\runtime.dev.toml')) -replace "`r`n", "`n"
    $devKeys = @{}
    foreach ($line in $dev -split "`n") { $k = & $keyOf $line; if ($k) { $devKeys[$k] = $true } }
    $kept = foreach ($line in $player -split "`n") { $k = & $keyOf $line; if (-not ($k -and $devKeys.ContainsKey($k))) { $line } }
    $text = (($kept -join "`n").TrimEnd() + "`n`n" + $dev.TrimEnd() + "`n") -replace '@ROOT@', ($Root -replace '\\', '/')
}
$dest = Join-Path (Join-Path $Root $BuildDir) 'fm4.toml'
[IO.File]::WriteAllText($dest, $text, (New-Object Text.UTF8Encoding $false))
if (-not $EndUser) {
    foreach ($d in 'data\user', 'data\cache') { New-Item -ItemType Directory -Force (Join-Path $Root $d) | Out-Null }
}
Write-Host "wrote $dest$(if ($EndUser) { ' (end-user: the player config alone)' })"
