param(
    [Parameter(Mandatory = $true)]
    [string]$SymbolsDir,

    # Checkout of this repository at $Revision
    [Parameter(Mandatory = $true)]
    [string]$SourceDir,

    [Parameter(Mandatory = $true)]
    [ValidatePattern('^[0-9a-f]{40}$')]
    [string]$Revision,

    # Print the source path and the symsrv-scripts command instead of running them
    [switch]$DryRun
)

$ErrorActionPreference = 'Stop'

$symsrvTag = 'v1.3.0'

# main.ps1 runs from its own folder, so the paths must be absolute
$SymbolsDir = (Resolve-Path -LiteralPath $SymbolsDir).Path

# The pipeline builds in <workspace parent>\<revision>\plugins\obs-sl-browser, and the PDBs record that path.
$sourceRoot = Join-Path (Split-Path -Parent (Resolve-Path -LiteralPath $SourceDir).Path) "$Revision\plugins\obs-sl-browser"
$buildRoot = Split-Path -Parent (Split-Path -Parent $sourceRoot)

$mainArgs = @(
    '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', '.\main.ps1',
    '-localSourceDir', $sourceRoot,
    '-repo_userId', 'streamlabs',
    '-repo_name', 'obs-sl-browser',
    '-repo_branch', $Revision,
    '-pdbPaths', $SymbolsDir,
    '-binPaths', $SymbolsDir
)

if ($DryRun) {
    Write-Output "DryRun: would copy $SourceDir to $sourceRoot"
    Write-Output "DryRun: would clone symsrv-scripts $symsrvTag and run: powershell.exe $($mainArgs -join ' ')"
    return
}

if (Test-Path -LiteralPath $buildRoot) {
    throw "$buildRoot already exists, refusing to use it for the source tree"
}

try {
    New-Item -ItemType Directory -Path $sourceRoot -Force | Out-Null
    Get-ChildItem -LiteralPath $SourceDir -Force | Where-Object { $_.Name -ne '.git' } |
        Copy-Item -Destination $sourceRoot -Recurse -Force

    git clone --depth 1 --branch $symsrvTag https://github.com/streamlabs/symsrv-scripts.git symsrv-scripts
    if ($LASTEXITCODE -ne 0) {
        throw "Cloning symsrv-scripts failed with exit code $LASTEXITCODE"
    }

    # Retry for 5 minutes
    Push-Location symsrv-scripts
    try {
        $startTime = Get-Date
        $maxDuration = New-TimeSpan -Minutes 5
        $symbolExitCode = 1

        while ($symbolExitCode -ne 0) {
            & powershell.exe @mainArgs
            $symbolExitCode = $LASTEXITCODE

            if ($symbolExitCode -ne 0) {
                if (((Get-Date) - $startTime) -ge $maxDuration) {
                    break
                }
                Start-Sleep -Seconds 10
            }
        }
    }
    finally {
        Pop-Location
    }

    if ($symbolExitCode -ne 0) {
        throw "Symbol processing script exited with error code $symbolExitCode"
    }
}
finally {
    Remove-Item -LiteralPath $buildRoot -Recurse -Force -ErrorAction SilentlyContinue
}