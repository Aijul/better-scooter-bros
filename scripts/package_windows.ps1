param(
    [string]$Version = "0.1.0",
    [string]$BuildDir = "build/Release",
    [string]$OutDir = "dist"
)

$ErrorActionPreference = "Stop"

$packageName = "BetterScooterBros-v$Version-Windows-x64"
$stageDir = Join-Path $OutDir $packageName
$zipPath = Join-Path $OutDir "$packageName.zip"

if (Test-Path $stageDir) {
    Remove-Item -Recurse -Force $stageDir
}
if (Test-Path $zipPath) {
    Remove-Item -Force $zipPath
}

New-Item -ItemType Directory -Force -Path $stageDir | Out-Null

$filesToCopy = @(
    (Join-Path $BuildDir "BetterScooterBros.asi"),
    (Join-Path $BuildDir "BetterScooterBrosInstaller.exe"),
    "BetterScooterBros.ini",
    "signatures.ini",
    "installer/INSTALL.txt",
    "README.md"
)

foreach ($file in $filesToCopy) {
    if (-not (Test-Path $file)) {
        throw "Required package file not found: $file"
    }
    Copy-Item $file $stageDir
}

Compress-Archive -Path (Join-Path $stageDir "*") -DestinationPath $zipPath -Force
$hash = (Get-FileHash $zipPath -Algorithm SHA256).Hash
"$hash  $packageName.zip" | Out-File -Encoding ascii (Join-Path $OutDir "$packageName.sha256")

Write-Host "Packaged Windows release: $zipPath"
Write-Host "SHA-256: $hash"
