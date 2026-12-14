param(
    [Parameter(Mandatory = $true)] [string] $RuntimeDirectory,
    [Parameter(Mandatory = $true)] [string] $Executable
)

$runtimeRoot = (Resolve-Path -LiteralPath $RuntimeDirectory).Path
$binaryFiles = @(
    Get-Item -LiteralPath $Executable
    Get-ChildItem -LiteralPath $runtimeRoot -Recurse -File -Filter '*.dll'
)
$pathDirectories = @($env:PATH -split ';' | Where-Object { $_ })
$windowsSystem = Join-Path $env:WINDIR 'System32'
$missing = [System.Collections.Generic.List[string]]::new()

foreach ($binary in $binaryFiles) {
    $output = & dumpbin.exe /nologo /dependents $binary.FullName 2>&1
    if ($LASTEXITCODE -ne 0) {
        throw "dumpbin failed for $($binary.FullName): $output"
    }

    foreach ($line in $output) {
        if ($line -notmatch '^\s+(?<name>[A-Za-z0-9_.+-]+\.dll)\s*$') { continue }
        $name = $Matches.name
        if ($name -match '^(api-ms-win-|ext-ms-win-)') { continue }

        $directories = @($runtimeRoot, $binary.DirectoryName, $windowsSystem) + $pathDirectories
        $resolved = $false
        foreach ($directory in ($directories | Select-Object -Unique)) {
            if (Test-Path -LiteralPath (Join-Path $directory $name) -PathType Leaf) {
                $resolved = $true
                break
            }
        }
        if (-not $resolved) {
            $missing.Add("$($binary.Name) -> $name")
        }
    }
}

if ($missing.Count -gt 0) {
    $missing | ForEach-Object { Write-Error "Unresolved PE import: $_" }
    exit 1
}

Write-Host "Resolved imports for $($binaryFiles.Count) camera scene test runtime binaries."
