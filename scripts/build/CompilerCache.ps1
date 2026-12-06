# The optional compile cache: Mozilla's sccache (Tools\sccache, bootstrap\toolchain.json) as CMake's compiler launcher
# for a build's C and C++ compiles. Dot-sourced by the build scripts behind their -CompilerCache switch:
#
#   . scripts\build\CompilerCache.ps1
#   $launcher = Get-CompilerCacheArgs -Enable:$CompilerCache [-BaseDirs $Root, $Out]   # CMake -D arguments
#   cmake -S ... -B ... @launcher
#   ...build...
#   Write-CompilerCacheStats
#
# What a hit means: sccache runs the preprocessor on every compile and keys the object on the compiler's own bytes, the
# arguments and the preprocessed text (env.ps1 turns its "direct mode" off, which would key on recorded header files
# instead). A changed header, define or flag changes the key, so it can never reuse an old object; file times play no
# part. The dependency file a hit leaves is the one this compile's own preprocessor run wrote.
#
# Folders. The preprocessed text holds every file's absolute path, so by default a hit needs the same source and build
# folders: the object is then exactly the one a compile would make. -BaseDirs takes the folders given out of the key,
# so a build in another folder (a release's new scratch copy) hits what an earlier folder stored; only for builds whose
# objects hold no folder: the Linux builds map every path (-ffile-prefix-map) and their C++ ABI names nothing after a
# folder. Windows builds must not: clang's Microsoft C++ ABI names each anonymous namespace after a hash of the source
# file's absolute path (RTTI names in the exe; no prefix map changes it), so a hit from another folder would put that
# folder's names into the binary. Windows trees get cross-folder hits by building at the same path (a junction).
# The base folders are a setting of sccache's server, so each set gets a server of its own, on a port from the set
# (4300-4799), started here and stopping itself after 10 idle minutes; a build run inside another reuses the outer
# server when it has exactly the same folders, or covers them.
#
# Without -CompilerCache the launcher is cleared (an empty CMAKE_<LANG>_COMPILER_LAUNCHER), so a tree configured with
# the cache before builds without it again.

$script:FM4CacheExe = Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) 'Tools\sccache\sccache.exe'
$script:FM4CacheStart = $null

function Get-CompilerCacheStatsJson {
    $text = & $script:FM4CacheExe --show-stats --stats-format=json 2>$null
    if ($LASTEXITCODE -ne 0 -or -not $text) { return $null }
    try { return (($text -join "`n") | ConvertFrom-Json) } catch { return $null }
}

# The server answering on SCCACHE_SERVER_PORT is usable: this cache folder, no direct mode, and base folders equal to
# $Dirs (or, with $Cover, a superset of a non-empty $Dirs).
function Test-CompilerCacheServer($s, [string[]]$Dirs, [switch]$Cover) {
    if (-not $s -or $s.use_preprocessor_cache_mode) { return $false }
    # (cache_location quotes the folder with its backslashes doubled)
    if (-not "$($s.cache_location)".ToLowerInvariant().Contains(($env:SCCACHE_DIR -replace '\\', '\\').ToLowerInvariant())) {
        return $false
    }
    $have = @($s.basedirs | Where-Object { $_ })
    if ($Cover -and $Dirs.Count -gt 0) { return @($Dirs | Where-Object { $have -notcontains $_ }).Count -eq 0 }
    return (($have | Sort-Object) -join '|') -eq (($Dirs | Sort-Object) -join '|')
}

# The CMake arguments that turn the launcher on (sccache, with the server for these base folders running) or off.
function Get-CompilerCacheArgs {
    param([switch]$Enable, [string[]]$BaseDirs = @())
    if (-not $Enable) { return @('-DCMAKE_C_COMPILER_LAUNCHER=', '-DCMAKE_CXX_COMPILER_LAUNCHER=') }
    if (-not (Test-Path -LiteralPath $script:FM4CacheExe)) {
        throw "-CompilerCache: no $script:FM4CacheExe (bootstrap\Install-Toolchain.ps1 -Only sccache)"
    }
    if (-not $env:SCCACHE_DIR) { throw '-CompilerCache: SCCACHE_DIR is not set: run . .\env.ps1 first' }
    # Only the preprocessed-text key (env.ps1 sets it too; the clients and the server read it).
    $env:SCCACHE_DIRECT = 'false'
    $exe = $script:FM4CacheExe -replace '\\', '/'
    $launcher = @("-DCMAKE_C_COMPILER_LAUNCHER=$exe", "-DCMAKE_CXX_COMPILER_LAUNCHER=$exe")
    # Absolute, as sccache shows them (lower case, forward slashes, a trailing slash).
    $norm = { param($p)
        $full = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($p)
        ($full -replace '\\', '/').TrimEnd('/').ToLowerInvariant() + '/' }
    $mine = @($BaseDirs | Where-Object { $_ } | ForEach-Object { & $norm $_ } | Sort-Object -Unique)
    # An outer build's server (an inherited port) with these folders: reuse it.
    if ($env:SCCACHE_SERVER_PORT) {
        $s = Get-CompilerCacheStatsJson
        if (Test-CompilerCacheServer $s $mine -Cover) {
            $script:FM4CacheStart = $s
            Write-Host "compile cache: sccache on port $env:SCCACHE_SERVER_PORT (the outer build's server), $env:SCCACHE_DIR"
            return $launcher
        }
    }
    if ($mine.Count) { $env:SCCACHE_BASEDIRS = ($mine | ForEach-Object { $_.TrimEnd('/') -replace '/', '\' }) -join ';' }
    elseif (Test-Path Env:\SCCACHE_BASEDIRS) { Remove-Item Env:\SCCACHE_BASEDIRS }
    # A port from the folder set; one taken by a server with other settings moves to the next.
    $sha = [Security.Cryptography.SHA256]::Create()
    $h = $sha.ComputeHash([Text.Encoding]::UTF8.GetBytes('fm4|' + ($mine -join '|')))
    $port0 = (([int]$h[0] -shl 8) + [int]$h[1]) % 500
    $ok = $false
    for ($i = 0; $i -lt 40 -and -not $ok; $i++) {
        $env:SCCACHE_SERVER_PORT = [string](4300 + (($port0 + $i) % 500))
        # (asking for the statistics starts a server with this environment when none answers)
        $s = Get-CompilerCacheStatsJson
        if (-not $s) {
            & $script:FM4CacheExe --start-server 2>&1 | Out-Null
            $s = Get-CompilerCacheStatsJson
        }
        $ok = Test-CompilerCacheServer $s $mine
    }
    if (-not $ok) { throw '-CompilerCache: could not start an sccache server (ports 4300-4799)' }
    $script:FM4CacheStart = $s
    $where = if ($mine.Count) { 'base folders ' + ($mine -join ', ') } else { 'no base folders (hits need the same folders)' }
    Write-Host ("compile cache: sccache on port {0}, {1} (at most {2}), {3}" -f $env:SCCACHE_SERVER_PORT, $env:SCCACHE_DIR,
                $env:SCCACHE_CACHE_SIZE, $where)
    return $launcher
}

# Hits and misses since Get-CompilerCacheArgs (the server's counters; another build on the same server counts too).
function Write-CompilerCacheStats {
    if (-not $script:FM4CacheStart) { return }
    $s = Get-CompilerCacheStatsJson
    if (-not $s) { return }
    $sum = { param($o) $n = 0; if ($o -and $o.counts) { foreach ($p in $o.counts.PSObject.Properties) { $n += [int64]$p.Value } }; $n }
    $a = $script:FM4CacheStart.stats
    $hits = (& $sum $s.stats.cache_hits) - (& $sum $a.cache_hits)
    $miss = (& $sum $s.stats.cache_misses) - (& $sum $a.cache_misses)
    $nc = ([int64]$s.stats.requests_not_cacheable + [int64]$s.stats.non_cacheable_compilations) -
          ([int64]$a.requests_not_cacheable + [int64]$a.non_cacheable_compilations)
    $err = [int64]$s.stats.cache_read_errors + [int64]$s.stats.cache_write_errors - [int64]$a.cache_read_errors -
           [int64]$a.cache_write_errors
    Write-Host ("compile cache: {0} hits, {1} misses, {2} not cacheable, {3} cache errors (port {4}); cache {5:N2} GB" -f
                $hits, $miss, $nc, $err, $env:SCCACHE_SERVER_PORT, ([double]$s.cache_size / 1GB))
}
