#requires -Version 5.1
param(
    [ValidateSet('Release')]
    [string]$Configuration = 'Release',
    [ValidateSet('x64')]
    [string]$Platform = 'x64'
)

$ErrorActionPreference = 'Stop'

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$project = Join-Path $scriptDir 'ApdAacp\ApdAacp.vcxproj'
$repoRoot = Resolve-Path (Join-Path $scriptDir '..\..')
$outDir = Join-Path $repoRoot 'Build\Driver\x64\Release'

function Find-MsBuild {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $installPath = & $vswhere -latest -products * -requires Microsoft.Component.MSBuild -property installationPath
        if ($installPath) {
            $msbuild = Join-Path $installPath 'MSBuild\Current\Bin\MSBuild.exe'
            if (Test-Path $msbuild) { return $msbuild }
        }
    }
    throw 'MSBuild not found. Install Visual Studio 2022 with Desktop C++ and WDK.'
}

$msbuild = Find-MsBuild
Write-Host "Building ApdAacp driver with $msbuild"

& $msbuild $project /p:Configuration=$Configuration /p:Platform=$Platform /restore
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "Driver package output: $outDir"
Get-ChildItem $outDir -ErrorAction SilentlyContinue
