param(
    [Parameter(Mandatory)][string]$Destination,
    [string]$RuntimeDirectory
)

$ErrorActionPreference = 'Stop'
$manifest = Join-Path $PSScriptRoot '../../cmake/web-product-dependencies.json'
$package = (Get-Content -Raw $manifest | ConvertFrom-Json).icu
$archive = Join-Path $env:RUNNER_TEMP $package.archive
try {
    Invoke-WebRequest $package.url -OutFile $archive -MaximumRetryCount 3 -RetryIntervalSec 2
    if ((Get-FileHash $archive -Algorithm SHA256).Hash -ne $package.sha256) {
        throw "ICU checksum mismatch for $($package.archive)"
    }
    Expand-Archive -LiteralPath $archive -DestinationPath $Destination -Force
} finally {
    if (Test-Path -LiteralPath $archive) { Remove-Item -LiteralPath $archive }
}
if ($RuntimeDirectory) {
    New-Item -ItemType Directory -Force $RuntimeDirectory | Out-Null
    Copy-Item "$Destination/bin64/icuuc77.dll", "$Destination/bin64/icudt77.dll" $RuntimeDirectory
}
