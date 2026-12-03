# Removes everything the portable toolchain and builds created: Tools\ and out\.
# Also removes the CMake user package registry entry for rexglue if anything ever wrote one.
#   powershell -ExecutionPolicy Bypass -File bootstrap\Uninstall-Toolchain.ps1 [-KeepBuilds]
[CmdletBinding()]
param([switch]$KeepBuilds)
$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent $PSScriptRoot

$targets = @(Join-Path $Root 'Tools')
if (-not $KeepBuilds) { $targets += Join-Path $Root 'out' }
foreach ($t in $targets) {
    if (Test-Path $t) {
        Write-Host "removing $t"
        Remove-Item -Recurse -Force $t
    }
}

$key = 'HKCU:\Software\Kitware\CMake\Packages\rexglue'
if (Test-Path $key) {
    Write-Host "removing registry key $key"
    Remove-Item -Recurse -Force $key
}

$leftovers = @($targets | Where-Object { Test-Path $_ })
if ($leftovers.Count -eq 0 -and -not (Test-Path $key)) { Write-Host 'Toolchain removed; no files or registry entries remain.' }
else { Write-Warning "Could not remove: $($leftovers -join ', ')" }
