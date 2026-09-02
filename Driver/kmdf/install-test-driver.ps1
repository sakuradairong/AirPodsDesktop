#requires -Version 5.1
param(
    [switch]$TrustCert,
    [switch]$EnableTestSigning
)

$ErrorActionPreference = 'Stop'

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$packageDir = Join-Path $scriptDir 'ApdAacp\package'

if (-not (Test-Path $packageDir)) {
    & (Join-Path $scriptDir 'build-driver.ps1')
    $packageDir = Join-Path $scriptDir 'ApdAacp\package'
}

$inf = Join-Path $packageDir 'ApdAacp.inf'
if (-not (Test-Path $inf)) {
    throw "Driver package not found at $packageDir. Run build-driver.ps1 first."
}

if ($EnableTestSigning) {
    bcdedit /set testsigning on
    Write-Warning 'Test-signing enabled. Reboot required before the driver can load.'
}

if ($TrustCert) {
    $cer = Get-ChildItem $packageDir -Filter '*.cer' | Select-Object -First 1
    if ($cer) {
        Import-Certificate -FilePath $cer.FullName -CertStoreLocation Cert:\LocalMachine\Root | Out-Null
        Write-Host "Trusted certificate: $($cer.FullName)"
    }
}

pnputil /add-driver $inf /install
Write-Host 'Driver install requested. Pair AirPods and open the case once if the device node is missing.'
