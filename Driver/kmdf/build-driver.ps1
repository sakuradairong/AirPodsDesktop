#requires -Version 5.1
param(
    [ValidateSet('Release')]
    [string]$Configuration = 'Release',
    [ValidateSet('x64')]
    [string]$Platform = 'x64',
    [switch]$SkipSigning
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
            $msbuildDir = Join-Path $installPath 'MSBuild\Current\Bin'
            $nativeMsBuild = Join-Path $msbuildDir 'amd64\MSBuild.exe'
            $useNativeMsBuild =
                [Environment]::Is64BitOperatingSystem -and (Test-Path $nativeMsBuild)
            if ($useNativeMsBuild) {
                return $nativeMsBuild
            }

            $msbuild = Join-Path $msbuildDir 'MSBuild.exe'
            if (Test-Path $msbuild) {
                return $msbuild
            }
        }
    }
    throw 'MSBuild not found. Install Visual Studio 2022 with Desktop C++ and WDK.'
}

$msbuild = Find-MsBuild
Write-Host "Building ApdAacp driver with $msbuild"

$msbuildArguments = @(
    "/p:Configuration=$Configuration"
    "/p:Platform=$Platform"
    '/restore'
)
if ($SkipSigning) {
    $msbuildArguments += '/p:EnableTestSign=false'
}

& $msbuild $project @msbuildArguments
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "Driver package output: $outDir"
Get-ChildItem $outDir -ErrorAction SilentlyContinue
