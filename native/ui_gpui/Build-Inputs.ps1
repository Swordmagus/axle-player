#Requires -Version 7
# These routines have no side effects when sourced by the packaging tests.
function Get-SourceIdentity {
    param([Parameter(Mandatory)][object[]]$Records)
    # Windows paths use ordinal, case-insensitive keys. No absolute checkout
    # prefix or enumeration order enters the id. Ambiguous names are errors.
    $rows = [Collections.Generic.SortedDictionary[string,string]]::new([StringComparer]::Ordinal)
    foreach ($item in $Records) {
        $key = $item.relativePath.Replace('\','/').ToUpperInvariant()
        if ($key -match '(^/|:|//|(^|/)\.\.?(/|$)|[\x00-\x1f])' -or !$key -or
            $item.hash -notmatch '^[0-9a-f]{64}$' -or "$($item.length)" -notmatch '^\d+$') {
            throw "Invalid input record for $key"
        }
        $value = $item.length.ToString([Globalization.CultureInfo]::InvariantCulture) +
            [char]0 + $item.hash.ToUpperInvariant()
        if ($rows.ContainsKey($key)) { throw "Duplicate build input $key" }
        $rows.Add($key,$value)
    }
    $digest = [Security.Cryptography.IncrementalHash]::CreateHash('SHA256')
    try {
        $digest.AppendData([Text.Encoding]::UTF8.GetBytes('MediaPlayer/source/v2' + [char]10))
        foreach ($row in $rows.GetEnumerator()) {
            $digest.AppendData([Text.Encoding]::UTF8.GetBytes($row.Key + [char]0 + $row.Value + [char]10))
        }
        [Convert]::ToHexString($digest.GetHashAndReset())
    } finally { $digest.Dispose() }
}

function Get-InputRecords {
    param([string[]]$Paths,[Collections.IDictionary]$Roots)
    foreach ($file in $Paths) {
        $full = [IO.Path]::GetFullPath($file)
        $relative = $null
        foreach ($root in $Roots.GetEnumerator()) {
            $candidate = [IO.Path]::GetRelativePath($root.Value,$full).Replace('\','/')
            if (!$candidate.StartsWith('../') -and ![IO.Path]::IsPathRooted($candidate)) {
                $relative = "$($root.Key)/$candidate"
                break
            }
        }
        if (!$relative) { throw "No source root for $full" }
        [pscustomobject]@{
            Path = $full; relativePath = $relative
            Length = [IO.FileInfo]::new($full).Length
            Hash = (Get-FileHash -LiteralPath $full -Algorithm SHA256).Hash
        }
    }
}

function Get-BridgeDependencies {
    param([string]$Compiler,[string[]]$Flags,[string[]]$Sources,[string]$Log)
    # Ask the same compiler for the non-system include closure before opening
    # the output DLL. Clang emits Windows make dependencies with forward slashes.
    $scan = @($Flags | Where-Object { $_ -notmatch '^(-shared$|-static$|-Wl,)' })
    $lines = @(& $Compiler @scan -MM -MT bridge @Sources 2> $Log)
    if ($LASTEXITCODE) {
        Get-Content -LiteralPath $Log -Tail 30 | Out-Host
        throw "Could not enumerate bridge dependencies. See $Log"
    }
    $paths = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($line in $lines) {
        $body = ($line -replace '^bridge:\s*','' -replace '\\$','').Trim()
        foreach ($escaped in ($body -split '(?<!\\)\s+')) {
            if (!$escaped) { continue }
            $path = $escaped.Replace('\ ',' ').Replace('\#','#').Replace('$$','$')
            if (![IO.Path]::IsPathFullyQualified($path)) { throw "Unexpected Clang dependency $path" }
            [void]$paths.Add([IO.Path]::GetFullPath($path))
        }
    }
    foreach ($file in $Sources) {
        if (!$paths.Contains([IO.Path]::GetFullPath($file))) { throw "Clang omitted $file" }
    }
    $paths | Sort-Object
}

function Assert-ZedInputs {
    param([string]$Zed,[string]$Revision,[string]$Patch,[Collections.IDictionary]$Copies)
    # Compare with HEAD + the exact player patch in a scratch index. Reverse
    # applicability alone accepts unrelated edits even inside a patched file.
    $index = Join-Path (Split-Path $Zed) ("gpui-" + [guid]::NewGuid() + '.index')
    $oldIndex = $env:GIT_INDEX_FILE
    try {
        $head = git -C $Zed rev-parse HEAD
        if ($LASTEXITCODE -or $head -ne $Revision) { throw 'Unexpected GPUI source revision' }
        $env:GIT_INDEX_FILE = $index
        git -C $Zed read-tree $Revision
        if ($LASTEXITCODE) { throw 'Could not read the pinned GPUI tree' }
        git -C $Zed apply --cached --whitespace=nowarn $Patch
        if ($LASTEXITCODE) { throw 'The GPUI patch does not match the pinned revision' }
        # A fresh index makes Git inspect every file. Suppress conversion
        # warnings for that read only. Keep the checkout's actual EOL rules.
        $dirty = @(git -C $Zed -c core.safecrlf=false diff --no-ext-diff --name-only)
        if ($LASTEXITCODE) { throw 'Could not verify the GPUI checkout' }
        if ($dirty) { throw "Unexpected GPUI change at $($dirty[0])" }
        # Intentionally include ignored paths. They can also affect compilation.
        $others = @(git -C $Zed ls-files --others)
        if ($LASTEXITCODE) { throw 'Could not enumerate extra GPUI inputs' }
        foreach ($file in $others) {
            if (!$Copies.Contains($file)) { throw "Unexpected GPUI file at $file" }
        }
        foreach ($copy in $Copies.GetEnumerator()) {
            $target = Join-Path $Zed $copy.Key
            if ((Get-FileHash -LiteralPath $target).Hash -ne (Get-FileHash -LiteralPath $copy.Value).Hash) {
                throw "GPUI integration copy differs at $($copy.Key)"
            }
        }
        $patched = @(git -C $Zed diff --cached --name-only $Revision)
        if ($LASTEXITCODE -or !$patched) { throw 'Could not enumerate patched GPUI files' }
        foreach ($file in $patched + @($Copies.Keys)) { Join-Path $Zed $file }
    } finally {
        $env:GIT_INDEX_FILE = $oldIndex
        [IO.File]::Delete($index)
    }
}

function Assert-ClosedLayout {
    param([string]$Root,[string[]]$Files,[switch]$AllowMissing,[string]$RuntimeTarget)
    # Never recurse into a shared junction, or write through an unexpected link.
    $rootItem = Get-Item -LiteralPath $Root -Force
    if ($rootItem.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Unexpected link at $Root" }
    $pending = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($file in $Files) {
        if (!$pending.Add($file.Replace('\','/'))) { throw "Duplicate package path $file" }
    }
    $linked = $false
    foreach ($item in Get-ChildItem -LiteralPath $Root -Force -Recurse) {
        $relative = [IO.Path]::GetRelativePath($Root,$item.FullName).Replace('\','/')
        if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) {
            if ($RuntimeTarget -and $relative -eq 'runtimes' -and $item.LinkType -eq 'Junction' -and
                $item.ResolveLinkTarget($false).FullName -eq [IO.Path]::GetFullPath($RuntimeTarget)) {
                $linked = $true
                continue
            }
            throw "Unexpected package link $relative in $Root"
        }
        if (!$item.PSIsContainer -and !$pending.Remove($relative)) {
            throw "Unexpected package file $relative in $Root"
        }
    }
    if (!$AllowMissing) {
        if ($RuntimeTarget -and !$linked) { throw "Missing runtime link in $Root" }
        foreach ($missing in $pending) { throw "Missing package file $missing in $Root" }
    }
}
