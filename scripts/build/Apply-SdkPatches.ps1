# Recreates the local 'fm4' branch of sdk\rexglue-sdk: upstream base commit + patches\rexglue\*.patch.
# The superproject pins the submodule to that local branch, which exists only on this machine, so a
# fresh clone runs this after 'git submodule update --init'. Run after '. .\env.ps1'.
# The base is upstream's release v0.10.1 (= nightly 0.10.0.24, bd833a2a); earlier
# it was nightly 0.10.0.15 (5cf287f4).
[CmdletBinding()]
param([string]$Base = 'bd833a2ab69d305f99ddf57418fc38ffec8af93d')
$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$Sdk = Join-Path $Root 'sdk\rexglue-sdk'
$patches = @(Get-ChildItem (Join-Path $Root 'patches\rexglue') -Filter '*.patch' | Sort-Object Name | ForEach-Object FullName)

& git -C $Sdk fetch -q origin
& git -C $Sdk checkout -q -B fm4 $Base
if ($LASTEXITCODE -ne 0) { throw "cannot check out base $Base" }
& git -C $Sdk submodule update -q --init --recursive
if ($patches.Count -gt 0) {
    & git -C $Sdk am -q --keep-cr @patches
    if ($LASTEXITCODE -ne 0) { & git -C $Sdk am --abort; throw 'patch series failed to apply' }
}
& git -C $Sdk log --oneline -n ($patches.Count + 1)
