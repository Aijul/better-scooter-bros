param(
    [string]$Version = "0.1.0",
    [string]$BuildDir = "build/Release",
    [string]$OutDir = "dist"
)

$ErrorActionPreference = "Stop"

$installerPkgName = "BetterScooterBros-v$Version-Windows-x64-Installer"
$asiOnlyPkgName   = "BetterScooterBros-v$Version-Windows-x64-ASI-Only"

$installerStage = Join-Path $OutDir $installerPkgName
$asiOnlyStage   = Join-Path $OutDir $asiOnlyPkgName

$installerZip = Join-Path $OutDir "$installerPkgName.zip"
$asiOnlyZip   = Join-Path $OutDir "$asiOnlyPkgName.zip"
$standaloneAsi = Join-Path $OutDir "BetterScooterBros.asi"

foreach ($path in @($installerStage, $asiOnlyStage, $installerZip, $asiOnlyZip, $standaloneAsi)) {
    if (Test-Path $path) {
        Remove-Item -Recurse -Force $path
    }
}

New-Item -ItemType Directory -Force -Path $installerStage | Out-Null
New-Item -ItemType Directory -Force -Path $asiOnlyStage | Out-Null

$asiBinary = Join-Path $BuildDir "BetterScooterBros.asi"
$installerExe = Join-Path $BuildDir "BetterScooterBrosInstaller.exe"

$installerFiles = @(
    $asiBinary,
    $installerExe,
    "BetterScooterBros.ini",
    "signatures.ini",
    "installer/INSTALL.txt",
    "README.md"
)

$asiOnlyFiles = @(
    $asiBinary,
    "BetterScooterBros.ini",
    "signatures.ini"
)

foreach ($file in $installerFiles) {
    if (-not (Test-Path $file)) {
        throw "Required file not found: $file"
    }
    Copy-Item $file $installerStage
}

foreach ($file in $asiOnlyFiles) {
    Copy-Item $file $asiOnlyStage
}

Copy-Item $asiBinary $standaloneAsi

Compress-Archive -Path (Join-Path $installerStage "*") -DestinationPath $installerZip -Force
Compress-Archive -Path (Join-Path $asiOnlyStage "*") -DestinationPath $asiOnlyZip -Force

$checksumLines = @(
    "$((Get-FileHash $installerZip -Algorithm SHA256).Hash)  $installerPkgName.zip",
    "$((Get-FileHash $asiOnlyZip -Algorithm SHA256).Hash)  $asiOnlyPkgName.zip",
    "$((Get-FileHash $standaloneAsi -Algorithm SHA256).Hash)  BetterScooterBros.asi"
)
$checksumLines | Out-File -Encoding ascii (Join-Path $OutDir "BetterScooterBros-v$Version-SHA256.txt")

Write-Host "Packaged Windows releases:"
Write-Host "  1. Installer Package: $installerZip"
Write-Host "  2. ASI-Only Package:  $asiOnlyZip"
Write-Host "  3. Standalone ASI:    $standaloneAsi"
