param(
    [string]$Version = "0.8.0",
    [string]$BuildDir = "build/Release",
    [string]$OutDir = "dist"
)

$ErrorActionPreference = "Stop"

$installerPkgName  = "BetterScooterBros-v$Version-Windows-x64-Installer"
$asiVisePkgName    = "BetterScooterBros-v$Version-Windows-x64-ASI-VISE"
$dllStandaloneName = "BetterScooterBros-v$Version-Windows-x64-DLL-Standalone"

$installerStage  = Join-Path $OutDir $installerPkgName
$asiViseStage    = Join-Path $OutDir $asiVisePkgName
$dllStage        = Join-Path $OutDir $dllStandaloneName

$installerZip   = Join-Path $OutDir "$installerPkgName.zip"
$asiViseZip     = Join-Path $OutDir "$asiVisePkgName.zip"
$dllZip         = Join-Path $OutDir "$dllStandaloneName.zip"
$standaloneAsi  = Join-Path $OutDir "BetterScooterBros.asi"
$standaloneDll  = Join-Path $OutDir "BetterScooterBros.dll"

foreach ($path in @($installerStage, $asiViseStage, $dllStage, $installerZip, $asiViseZip, $dllZip, $standaloneAsi, $standaloneDll)) {
    if (Test-Path $path) {
        Remove-Item -Recurse -Force $path
    }
}

New-Item -ItemType Directory -Force -Path $installerStage, $asiViseStage, $dllStage | Out-Null

$asiBinary    = Join-Path $BuildDir "BetterScooterBros.asi"
$dllBinary    = Join-Path $BuildDir "BetterScooterBros.dll"
$installerExe = Join-Path $BuildDir "BetterScooterBrosInstaller.exe"

$installerFiles = @(
    $asiBinary,
    $installerExe,
    "BetterScooterBros.ini",
    "installer/INSTALL.txt",
    "README.md"
)

$asiViseFiles = @(
    $asiBinary,
    "BetterScooterBros.ini"
)

$dllStandaloneFiles = @(
    $dllBinary,
    "BetterScooterBros.ini"
)

foreach ($file in ($installerFiles + $dllStandaloneFiles | Select-Object -Unique)) {
    if (-not (Test-Path $file)) {
        throw "Required file not found: $file"
    }
}

foreach ($file in $installerFiles)     { Copy-Item $file $installerStage }
foreach ($file in $asiViseFiles)       { Copy-Item $file $asiViseStage }
foreach ($file in $dllStandaloneFiles) { Copy-Item $file $dllStage }

Copy-Item $asiBinary $standaloneAsi
Copy-Item $dllBinary $standaloneDll

Compress-Archive -Path (Join-Path $installerStage "*") -DestinationPath $installerZip -Force
Compress-Archive -Path (Join-Path $asiViseStage "*")   -DestinationPath $asiViseZip   -Force
Compress-Archive -Path (Join-Path $dllStage "*")       -DestinationPath $dllZip       -Force

$checksumLines = @(
    "$((Get-FileHash $installerZip -Algorithm SHA256).Hash)  $installerPkgName.zip",
    "$((Get-FileHash $asiViseZip -Algorithm SHA256).Hash)  $asiVisePkgName.zip",
    "$((Get-FileHash $dllZip -Algorithm SHA256).Hash)  $dllStandaloneName.zip",
    "$((Get-FileHash $standaloneAsi -Algorithm SHA256).Hash)  BetterScooterBros.asi",
    "$((Get-FileHash $standaloneDll -Algorithm SHA256).Hash)  BetterScooterBros.dll"
)
$checksumLines | Out-File -Encoding ascii (Join-Path $OutDir "BetterScooterBros-v$Version-SHA256.txt")

Write-Host "Packaged Windows releases:"
Write-Host "  1. Installer Package (VISE ASI): $installerZip"
Write-Host "  2. ASI-VISE Package:             $asiViseZip"
Write-Host "  3. DLL-Standalone (No VISE):     $dllZip"
Write-Host "  4. Standalone ASI:               $standaloneAsi"
Write-Host "  5. Standalone DLL:               $standaloneDll"
