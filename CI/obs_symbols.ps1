param(
    # Defaults to the obs.ver of this checkout
    [ValidatePattern('^[0-9A-Za-z][0-9A-Za-z.\-]*$')]
    [string]$ObsVersion,

    # Download and extract only; skip the store lookup, symsrv-scripts and the upload
    [switch]$DryRun,

    # With -DryRun, also clone the OBS sources into the work dir to show the computed submodule mapping
    [switch]$DryRunClone
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

if (-not $ObsVersion) {
    $ObsVersion = (Get-Content -LiteralPath (Join-Path $PSScriptRoot '..\obs.ver') -Raw).Trim()
    if ($ObsVersion -notmatch '^[0-9A-Za-z][0-9A-Za-z.\-]*$') {
        throw "Invalid OBS version '$ObsVersion' in obs.ver"
    }
}

$symsrvTag = 'v1.3.0'
$bucket = 'slobs-symbol.streamlabs.com'
$region = 'us-east-2'
$manifestKey = "manifests/obs-studio/$ObsVersion.txt"
$releaseUrl = "https://github.com/obsproject/obs-studio/releases/download/$ObsVersion"
$maxAttempts = 3

function Invoke-WithRetry {
    param(
        [scriptblock]$Action,
        [string]$Description
    )

    for ($attempt = 1; ; $attempt++) {
        try {
            return & $Action
        }
        catch {
            if ($attempt -ge $maxAttempts) {
                throw "$Description failed after $attempt attempts: $($_.Exception.Message)"
            }
            Write-Warning "$Description failed (attempt $attempt of ${maxAttempts}): $($_.Exception.Message)"
            Start-Sleep -Seconds (10 * $attempt)
        }
    }
}

function Save-ObsAsset {
    param([string]$Name, [string]$Destination)

    $url = "$releaseUrl/$Name"
    Write-Output "Downloading $url"
    Invoke-WithRetry -Description "Download of $Name" -Action {
        try {
            Invoke-WebRequest -Uri $url -OutFile $Destination -UseBasicParsing
        }
        catch {
            if ($_.Exception.Response -and [int]$_.Exception.Response.StatusCode -eq 404) {
                # Not transient: OBS did not publish this asset for this version
                $script:maxAttempts = 1
                throw "OBS release $ObsVersion has no asset $Name ($url)"
            }
            throw
        }
    } | Out-Null
}

# Builds the main.ps1 -subModules value. Without it every source under an OBS submodule is attributed to
# obsproject/obs-studio, which yields 404 source links. The indexer takes the first matching folder, so
# nested submodules must come before their parents.
function Get-SubModulesArg {
    param([string]$Root)

    # No embedded double quotes: Windows PowerShell 5.1 splits them when calling native commands
    $lines = git -C $Root submodule foreach --recursive --quiet 'echo $displaypath,$(git config --get remote.origin.url),$sha1'
    if ($LASTEXITCODE -ne 0) { throw "git submodule foreach exited with code $LASTEXITCODE" }

    $entries = foreach ($line in $lines) {
        $path, $url, $sha = $line.Trim() -split ','
        if ($url -match '^(?:https?://(?:[^/@]+@)?github\.com/|git@github\.com:|ssh://git@github\.com/)([^/]+)/([^/]+?)(?:\.git)?/?$') {
            [pscustomobject]@{ Path = $path; Entry = "$path,$($Matches[1]),$($Matches[2]),$sha" }
        }
        else {
            Write-Warning "Skipping submodule $path with non-GitHub remote '$url'; its sources stay unindexed"
        }
    }
    ($entries | Sort-Object { $_.Path.Length } -Descending | ForEach-Object { $_.Entry }) -join ';'
}

# Skip all the work when an earlier run already uploaded this OBS version. symsrv-scripts writes this
# manifest only after every symbol file has been copied to the bucket.
# The manifest is public-read and the bucket denies ListBucket, so a missing key answers 403, not 404.
if (-not $DryRun) {
    $manifestUrl = "https://s3.$region.amazonaws.com/$bucket/$manifestKey"
    $manifestStatus = 0
    try {
        $manifestStatus = [int](Invoke-WebRequest -Uri $manifestUrl -Method Head -UseBasicParsing).StatusCode
    }
    catch {
        if ($_.Exception.Response) { $manifestStatus = [int]$_.Exception.Response.StatusCode }
    }
    if ($manifestStatus -eq 200) {
        Write-Output "OBS $ObsVersion symbols already uploaded ($manifestKey exists), nothing to do."
        exit 0
    }
    Write-Output "No manifest for OBS $ObsVersion (HTTP $manifestStatus), uploading symbols."
}

$sourceRootCreated = $false
$scratchRoot = if ($env:RUNNER_TEMP) { $env:RUNNER_TEMP } else { [System.IO.Path]::GetTempPath() }
$workDir = Join-Path $scratchRoot "obs-symbols-$PID"
New-Item -ItemType Directory -Path $workDir | Out-Null

try {
    $pdbZip = Join-Path $workDir 'pdbs.zip'
    $binZip = Join-Path $workDir 'bins.zip'
    $pdbDir = Join-Path $workDir 'pdbs'
    $binDir = Join-Path $workDir 'bins'

    Save-ObsAsset -Name "OBS-Studio-$ObsVersion-Windows-x64-PDBs.zip" -Destination $pdbZip
    Save-ObsAsset -Name "OBS-Studio-$ObsVersion-Windows-x64.zip" -Destination $binZip

    Expand-Archive -LiteralPath $pdbZip -DestinationPath $pdbDir
    Expand-Archive -LiteralPath $binZip -DestinationPath $binDir
    Remove-Item -LiteralPath $pdbZip, $binZip -Force

    # Checkout path of OBS's own CI, recorded in its PDBs. The indexer only indexes sources that exist there.
    $sourceRoot = 'D:\a\obs-studio\obs-studio'
    $cloneArgs = @(
        'clone', '--depth', '1', '--branch', $ObsVersion, '--recurse-submodules', '--shallow-submodules',
        'https://github.com/obsproject/obs-studio.git', $sourceRoot
    )
    $symsrvDir = Join-Path $workDir 'symsrv-scripts'
    $mainArgs = @(
        '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $symsrvDir 'main.ps1'),
        '-localSourceDir', $sourceRoot,
        '-repo_userId', 'obsproject',
        '-repo_name', 'obs-studio',
        '-repo_branch', $ObsVersion,
        '-pdbPaths', $pdbDir,
        '-binPaths', $binDir
    )

    if ($DryRun) {
        if ($DryRunClone) {
            $dryRoot = Join-Path $workDir 'obs-src'
            git clone --depth 1 --branch $ObsVersion --recurse-submodules --shallow-submodules https://github.com/obsproject/obs-studio.git $dryRoot
            if ($LASTEXITCODE -ne 0) { throw "git clone exited with code $LASTEXITCODE" }
            Write-Output "DryRun: -subModules $(Get-SubModulesArg -Root $dryRoot)"
        }
        Write-Output "DryRun: would run: git $($cloneArgs -join ' ')"
        Write-Output "DryRun: would clone symsrv-scripts $symsrvTag and run: powershell.exe $($mainArgs -join ' ')"
        Write-Output "PDBs: $((Get-ChildItem -LiteralPath $pdbDir -Recurse -Filter *.pdb -File | Measure-Object).Count), PEs: $((Get-ChildItem -LiteralPath $binDir -Recurse -File | Where-Object { $_.Extension -in '.exe', '.dll', '.node' } | Measure-Object).Count)"
        return
    }

    if (Test-Path -LiteralPath $sourceRoot) {
        throw "$sourceRoot already exists, refusing to use it for the OBS sources"
    }
    $sourceRootCreated = $true
    Invoke-WithRetry -Description 'Clone of obs-studio' -Action {
        if (Test-Path -LiteralPath $sourceRoot) { Remove-Item -LiteralPath $sourceRoot -Recurse -Force }
        git @cloneArgs
        if ($LASTEXITCODE -ne 0) { throw "git clone exited with code $LASTEXITCODE" }
    } | Out-Null
    $subModulesArg = Get-SubModulesArg -Root $sourceRoot
    if ($subModulesArg) { $mainArgs += @('-subModules', $subModulesArg) }
    Invoke-WithRetry -Description 'Clone of symsrv-scripts' -Action {
        if (Test-Path -LiteralPath $symsrvDir) { Remove-Item -LiteralPath $symsrvDir -Recurse -Force }
        git clone --depth 1 --branch $symsrvTag https://github.com/streamlabs/symsrv-scripts.git $symsrvDir
        if ($LASTEXITCODE -ne 0) { throw "git clone exited with code $LASTEXITCODE" }
    } | Out-Null

    # Safe to repeat: symsrv-scripts skips files the store already has
    Push-Location $symsrvDir
    try {
        Invoke-WithRetry -Description 'Symbol upload' -Action {
            & powershell.exe @mainArgs
            if ($LASTEXITCODE -ne 0) { throw "main.ps1 exited with code $LASTEXITCODE" }
        } | Out-Null
    }
    finally {
        Pop-Location
    }
}
finally {
    Remove-Item -LiteralPath $workDir -Recurse -Force -ErrorAction SilentlyContinue
    if ($sourceRootCreated) {
        Remove-Item -LiteralPath $sourceRoot -Recurse -Force -ErrorAction SilentlyContinue
    }
}
