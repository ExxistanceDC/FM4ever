# Builds NVIDIA Streamline's MIT parts that FM4ever ships: sl.interposer, sl.common,
# sl.reflex and sl.pcl, from the source bootstrap\Install-Toolchain.ps1 fetched into
# Tools\streamline, with patches\streamline\*.patch applied, into out\sl\bin. fm4\CMakeLists.txt
# copies them next to FM4ever.exe. NVIDIA's frame-generation plugin (sl.dlss_g.dll) has no source
# and is never built or shipped: the player brings it (FM4ever Setup, NVIDIA DLSS).
#
# Run after '. .\env.ps1'. Rebuild only when the source, the patches or this build change.
#   powershell -ExecutionPolicy Bypass -File scripts\build\Build-Streamline.ps1
[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$Source = Join-Path $Root 'Tools\streamline'
$Work = Join-Path $Root 'out\sl\src'
$Build = Join-Path $Root 'out\sl\build'
$Bin = Join-Path $Root 'out\sl\bin'
$Lock = Get-Content (Join-Path $Root 'bootstrap\toolchain.lock.json') -Raw | ConvertFrom-Json
$Commit = $Lock.streamline.commit
if (-not (Test-Path (Join-Path $Source 'include\sl.h'))) {
    throw 'Tools\streamline is missing: bootstrap\Install-Toolchain.ps1 -Only streamline'
}
foreach ($f in $Lock.streamline.files.PSObject.Properties) {
    $hash = (Get-FileHash -Algorithm SHA256 (Join-Path $Source ($f.Name -replace '/', '\'))).Hash
    if ($hash -ne $f.Value) { throw "Tools\streamline\$($f.Name) is not the locked file (LFS not pulled?)" }
}

# A fresh copy of what the four modules compile (the source tree stays as fetched).
if (Test-Path $Work) { Remove-Item -Recurse -Force -LiteralPath $Work }
New-Item -ItemType Directory -Force -Path (Join-Path $Work 'external') | Out-Null
foreach ($d in 'include', 'source', 'shaders', 'external\json', 'external\nvapi', 'external\ngx-sdk',
               'external\nsight-sdk') {
    Copy-Item -Recurse -Force -Path (Join-Path $Source $d) -Destination (Join-Path $Work $d) -ErrorAction Stop
}
Copy-Item -Force (Join-Path $Source 'license.txt') $Work
# The Vulkan headers the sources include as external/vulkan/include (premake fetches them with
# packman): the SDK's own copy (Khronos, Apache 2.0 / MIT; compile-time only, FM4ever is D3D12).
$vk = Join-Path $Work 'external\vulkan\include'
New-Item -ItemType Directory -Force -Path $vk | Out-Null
Copy-Item -Recurse -Force (Join-Path $Root 'sdk\rexglue-sdk\thirdparty\vulkan-headers\include\*') $vk
Copy-Item -Force (Join-Path $Root 'sdk\rexglue-sdk\thirdparty\vulkan-loader\loader\generated\vk_layer_dispatch_table.h') (Join-Path $vk 'vulkan')

# The patches (LF; the files they change are turned to LF first - the repository stores CRLF).
$patches = @(Get-ChildItem (Join-Path $Root 'patches\streamline') -Filter '*.patch' | Sort-Object Name)
foreach ($p in $patches) {
    foreach ($line in (Get-Content $p.FullName | Where-Object { $_ -like '+++ b/*' })) {
        $file = Join-Path $Work ($line.Substring(6) -replace '/', '\')
        if (Test-Path $file) {
            $text = [IO.File]::ReadAllText($file) -replace "`r`n", "`n"
            [IO.File]::WriteAllText($file, $text, (New-Object Text.UTF8Encoding $false))
        }
    }
    # From the repository's root, into out/sl/src: git apply run inside a repository leaves out,
    # silently, any path outside the folder it runs in.
    Push-Location $Root
    try {
        & git apply --whitespace=nowarn --directory=out/sl/src $p.FullName
        if ($LASTEXITCODE -ne 0) { throw "patch failed: $($p.Name)" }
    } finally { Pop-Location }
    Write-Host "applied $($p.Name)"
}

& cmake -S (Join-Path $PSScriptRoot 'streamline') -B $Build -G Ninja -DCMAKE_C_COMPILER=cl `
    -DCMAKE_CXX_COMPILER=cl -DCMAKE_BUILD_TYPE=Release "-DSL_SRC=$($Work -replace '\\','/')" `
    "-DSL_GIT_COMMIT=$Commit" '-DSL_GIT_TAG=v2.14.1' "-DSL_OUT=$($Bin -replace '\\','/')" `
    "-DSL_TRIM=$($Root -replace '\\','/')"
if ($LASTEXITCODE -ne 0) { throw 'cmake configure failed' }
& cmake --build $Build
if ($LASTEXITCODE -ne 0) { throw 'build failed' }
Get-ChildItem $Bin -Filter 'sl.*.dll' | ForEach-Object {
    '{0,-20} {1,9:N0} bytes  SHA-256 {2}' -f $_.Name, $_.Length, (Get-FileHash -Algorithm SHA256 $_.FullName).Hash
}
