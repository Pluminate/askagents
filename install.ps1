# Pluminate AI Windows installer
# Usage: irm https://raw.githubusercontent.com/Pluminate/pluminate-cli/main/install.ps1 | iex

$ErrorActionPreference = "Stop"

$Repo = "Pluminate/pluminate-cli"
$AssetName = "pluminate-ai-windows-x64.zip"
$InstallDir = Join-Path $env:LOCALAPPDATA "pluminate-ai"

Write-Host "Installing pluminate-ai..." -ForegroundColor Cyan

# Fetch latest release metadata from GitHub
$ReleaseUrl = "https://api.github.com/repos/$Repo/releases/latest"
try {
    $Release = Invoke-RestMethod -Uri $ReleaseUrl -Headers @{ "User-Agent" = "pluminate-ai-installer" }
} catch {
    throw "Could not fetch the latest release from $ReleaseUrl. Ensure a release has been published."
}

$Asset = $Release.assets | Where-Object { $_.name -eq $AssetName } | Select-Object -First 1
if (-not $Asset) {
    throw "Release $($Release.tag_name) does not contain $AssetName."
}

$Version = $Release.tag_name
Write-Host "Downloading pluminate-ai $Version..." -ForegroundColor Gray

$TempDir = Join-Path ([System.IO.Path]::GetTempPath()) ("pluminate-ai-" + [System.Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $TempDir -Force | Out-Null
$ZipPath = Join-Path $TempDir $AssetName

try {
    Invoke-WebRequest -Uri $Asset.browser_download_url -OutFile $ZipPath -UseBasicParsing

    if (Test-Path $InstallDir) {
        Remove-Item -Path $InstallDir -Recurse -Force
    }
    New-Item -ItemType Directory -Path $InstallDir -Force | Out-Null
    Expand-Archive -Path $ZipPath -DestinationPath $InstallDir -Force
} finally {
    if (Test-Path $TempDir) {
        Remove-Item -Path $TempDir -Recurse -Force -ErrorAction SilentlyContinue
    }
}

# Add to user PATH if not already present
$UserPath = [Environment]::GetEnvironmentVariable("Path", "User")
$PathEntries = @()
if ($UserPath) {
    $PathEntries = $UserPath -split ";" | Where-Object { $_ -ne "" }
}

if ($PathEntries -notcontains $InstallDir) {
    $NewPath = ($PathEntries + $InstallDir) -join ";"
    [Environment]::SetEnvironmentVariable("Path", $NewPath, "User")
    $env:Path = "$env:Path;$InstallDir"
    Write-Host "Added $InstallDir to your user PATH." -ForegroundColor Gray
}

$ExePath = Join-Path $InstallDir "pluminate-ai.exe"
if (-not (Test-Path $ExePath)) {
    throw "Installation failed: $ExePath not found."
}

Write-Host ""
Write-Host "pluminate-ai $Version installed to $InstallDir" -ForegroundColor Green
Write-Host "Restart your terminal (or open a new PowerShell window) and run:" -ForegroundColor White
Write-Host "  pluminate-ai" -ForegroundColor Cyan
