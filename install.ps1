# Builds plumcode from source on Windows (x64) and installs it for the current user.
#
#   irm https://raw.githubusercontent.com/Pluminate/plumcode/main/install.ps1 | iex
#
# Options:  .\install.ps1 -Yes   install what the build needs without asking
#           .\install.ps1 -All   also install the missing agent CLIs without asking
# Piped into iex, set $env:PL_YES = "1" or $env:PL_ALL = "1" first.
# Run from a checkout, it builds that checkout; otherwise it clones (or updates) one.

# Everything runs in a child scope, and nothing calls `exit`: under iex that would close the window.
& {
    param([string[]]$Options, [string]$ScriptDir)

    $ErrorActionPreference = "Stop"

    $RepoUrl = "https://github.com/Pluminate/plumcode.git"
    $QtVersion = "6.8.2"
    $QtArch = "msvc2022_64"
    $QtRoot = Join-Path $env:LOCALAPPDATA "pluminate-qt"
    $SrcDir = if ($env:PL_SRC_DIR) { $env:PL_SRC_DIR } else { Join-Path $env:LOCALAPPDATA "plumcode-src" }
    $InstallDir = Join-Path $env:LOCALAPPDATA "Programs\plumcode"
    $All = ($env:PL_ALL -eq "1") -or ($Options -contains "-All")
    $Yes = $All -or ($env:PL_YES -eq "1") -or ($Options -contains "-Yes")

    function Say($text) { Write-Host "`n==> $text" -ForegroundColor Cyan }

    function Ask($question, $default) {
        if ($All) { return $true }
        if ($Yes) { return ($default -eq "y") }
        $hint = if ($default -eq "y") { "[Y/n]" } else { "[y/N]" }
        $reply = Read-Host "$question $hint"
        if (-not $reply) { $reply = $default }
        return ($reply -match "^[Yy]")
    }

    # Native commands do not stop the script on failure by themselves.
    function Invoke-Checked($exe, [string[]]$arguments) {
        & $exe @arguments
        if ($LASTEXITCODE -ne 0) { throw "$exe failed with exit code $LASTEXITCODE" }
    }

    function Have($name) { [bool](Get-Command $name -ErrorAction SilentlyContinue) }

    function Update-Path {
        $machine = [Environment]::GetEnvironmentVariable("Path", "Machine")
        $user = [Environment]::GetEnvironmentVariable("Path", "User")
        $env:Path = "$env:Path;$machine;$user"
    }

    function Install-WithWinget($label, $id, [string[]]$extra) {
        if (-not (Have "winget")) {
            throw "$label is missing and winget is not available. Install 'App Installer' from the Microsoft Store, then run this again."
        }
        if (-not (Ask "$label is missing. Do you want to install it?" "y")) { throw "$label is required" }
        $arguments = @("install", "--id", $id, "--exact", "--source", "winget",
                       "--accept-package-agreements", "--accept-source-agreements") + $extra
        & winget @arguments
        # 3010: installed, a restart is pending.
        if ($LASTEXITCODE -ne 0 -and $LASTEXITCODE -ne 3010) { throw "winget could not install $label (exit code $LASTEXITCODE)" }
        Update-Path
    }

    function Test-Python {
        if (-not (Have "python")) { return $false }
        # Windows ships a fake python.exe that only opens the Store.
        if ((Get-Command python).Source -like "*\WindowsApps\*") {
            $real = $false
            try { & python -c "pass"; $real = ($LASTEXITCODE -eq 0) } catch { }
            return $real
        }
        return $true
    }

    function Find-VcVars {
        $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
        if (-not (Test-Path $vswhere)) { return $null }
        $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if (-not $vs) { return $null }
        $bat = Join-Path $vs "VC\Auxiliary\Build\vcvars64.bat"
        if (Test-Path $bat) { return $bat }
        return $null
    }

    if ($env:OS -ne "Windows_NT") { throw "This script is for Windows." }

    # --- tools ---------------------------------------------------------------
    Update-Path
    if (-not (Have "git")) { Install-WithWinget "Git" "Git.Git" @() }

    if (-not (Find-VcVars)) {
        Install-WithWinget "Visual Studio 2022 C++ Build Tools (several GB)" "Microsoft.VisualStudio.2022.BuildTools" @(
            "--override", "--passive --wait --norestart --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended")
        if (-not (Find-VcVars)) {
            throw "The C++ compiler is still not there. Open 'Visual Studio Installer', add 'Desktop development with C++', then run this again."
        }
    }

    # Bring cl.exe and the Windows SDK into this session.
    $vcvars = Find-VcVars
    cmd /c "`"$vcvars`" >nul && set" | ForEach-Object {
        if ($_ -match "^([^=]+)=(.*)$") { Set-Item -Path "Env:$($matches[1])" -Value $matches[2] }
    }

    if (-not (Have "cmake")) { Install-WithWinget "CMake" "Kitware.CMake" @() }
    if (-not (Have "ninja")) { Install-WithWinget "Ninja" "Ninja-build.Ninja" @() }

    # --- Qt ------------------------------------------------------------------
    $qt = $null
    foreach ($candidate in @($env:QT_ROOT_DIR, (Join-Path $QtRoot "$QtVersion\$QtArch"), "C:\Qt\$QtVersion\$QtArch")) {
        if ($candidate -and (Test-Path (Join-Path $candidate "bin\windeployqt.exe"))) { $qt = $candidate; break }
    }
    if (-not $qt) {
        if (-not (Test-Python)) { Install-WithWinget "Python (to download Qt)" "Python.Python.3.12" @() }
        if (-not (Test-Python)) { throw "Python is installed but not on PATH yet. Open a new window and run this again." }
        if (-not (Ask "Qt $QtVersion is missing. Do you want to download it into $QtRoot?" "y")) { throw "Qt is required" }
        $venv = Join-Path $QtRoot "aqt"
        Invoke-Checked "python" @("-m", "venv", $venv)
        $venvPython = Join-Path $venv "Scripts\python.exe"
        Invoke-Checked $venvPython @("-m", "pip", "install", "--quiet", "aqtinstall")
        # aqt writes its log where it is started.
        Push-Location $venv
        try {
            Invoke-Checked $venvPython @("-m", "aqt", "install-qt", "windows", "desktop", $QtVersion, "win64_$QtArch", "--outputdir", $QtRoot)
        } finally { Pop-Location }
        $qt = Join-Path $QtRoot "$QtVersion\$QtArch"
    }

    # --- source --------------------------------------------------------------
    if ($ScriptDir -and (Test-Path (Join-Path $ScriptDir "cli\main.cpp"))) {
        $SrcDir = $ScriptDir
    } elseif (Test-Path (Join-Path $SrcDir ".git")) {
        Say "Updating $SrcDir"
        Invoke-Checked "git" @("-C", $SrcDir, "pull", "--ff-only")
    } else {
        Say "Cloning into $SrcDir"
        Invoke-Checked "git" @("clone", $RepoUrl, $SrcDir)
    }

    # --- build and install ---------------------------------------------------
    Say "Building"
    $build = Join-Path $SrcDir "build-install"
    Invoke-Checked "cmake" @("-S", $SrcDir, "-B", $build, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
                             "-DCMAKE_CXX_COMPILER=cl", "-DCMAKE_PREFIX_PATH=$qt")
    Invoke-Checked "cmake" @("--build", $build, "--target", "plumcode", "pluminate-voice")

    Say "Installing into $InstallDir"
    if (Test-Path $InstallDir) {
        try { Remove-Item -Path $InstallDir -Recurse -Force }
        catch { throw "Could not replace $InstallDir. Close any running plumcode and run this again." }
    }
    New-Item -ItemType Directory -Path (Join-Path $InstallDir "scripts") -Force | Out-Null
    Copy-Item (Join-Path $build "plumcode.exe") $InstallDir
    Copy-Item (Join-Path $build "pluminate-voice.exe") $InstallDir
    # whisper.cpp writes down what is said, on this computer. Without it everything but voice works.
    try {
        $zip = Join-Path $env:TEMP "pluminate-whisper.zip"
        $unpacked = Join-Path $env:TEMP "pluminate-whisper"
        Invoke-WebRequest -UseBasicParsing -OutFile $zip `
            -Uri "https://github.com/ggml-org/whisper.cpp/releases/download/b5907/whisper-bin-x64.zip"
        if ((Get-FileHash $zip -Algorithm SHA256).Hash -ne "ecca07b277d943e9b9f4712856a144b857271a6b333104e511e1988e80db582b") {
            throw "the download is not the file expected"
        }
        if (Test-Path $unpacked) { Remove-Item $unpacked -Recurse -Force }
        Expand-Archive $zip $unpacked
        New-Item -ItemType Directory -Path (Join-Path $InstallDir "whisper") -Force | Out-Null
        foreach ($file in "whisper-cli.exe", "whisper.dll", "ggml*.dll") {
            Copy-Item (Join-Path $unpacked "Release\$file") (Join-Path $InstallDir "whisper")
        }
        Remove-Item $zip, $unpacked -Recurse -Force
    } catch { Write-Warning "Voice input is not set up: $_" }
    Copy-Item (Join-Path $SrcDir "scripts\verify_ui.py") (Join-Path $InstallDir "scripts")
    $exe = Join-Path $InstallDir "plumcode.exe"
    Invoke-Checked (Join-Path $qt "bin\windeployqt.exe") @("--release", "--no-translations", $exe)
    Invoke-Checked $exe @("--help") | Out-Null
    # The old name keeps working, from the same folder so that it finds the same libraries.
    Copy-Item $exe (Join-Path $InstallDir "pluminate-ai.exe")

    $userPath = [Environment]::GetEnvironmentVariable("Path", "User")
    $entries = @($userPath -split ";" | Where-Object { $_ })
    # An install under the old name would be found first, and is out of date.
    $oldDir = Join-Path $env:LOCALAPPDATA "Programs\pluminate-ai"
    if (Test-Path $oldDir) {
        try {
            Remove-Item -Path $oldDir -Recurse -Force
            $entries = @($entries | Where-Object { $_ -ne $oldDir })
            [Environment]::SetEnvironmentVariable("Path", ($entries -join ";"), "User")
            $env:Path = (@($env:Path -split ";" | Where-Object { $_ -ne $oldDir }) -join ";")
        } catch { Write-Warning "Close any running pluminate-ai, delete $oldDir and run this again." }
    }
    if ($entries -notcontains $InstallDir) {
        [Environment]::SetEnvironmentVariable("Path", (($entries + $InstallDir) -join ";"), "User")
        Write-Host "Added $InstallDir to your user PATH."
    }
    if (($env:Path -split ";") -notcontains $InstallDir) { $env:Path = "$env:Path;$InstallDir" }

    # --- agent CLIs ----------------------------------------------------------
    Say "Agent CLIs (plumcode needs at least one, each with its own login)"
    $agents = @(
        @{ Name = "Claude Code (claude)"; Command = "claude"; Url = "https://claude.ai/install.ps1" },
        @{ Name = "Codex (codex)"; Command = "codex"; Url = "https://chatgpt.com/codex/install.ps1" },
        @{ Name = "Antigravity (agy)"; Command = "agy"; Url = "https://antigravity.google/cli/install.ps1" }
    )
    foreach ($agent in $agents) {
        if (Have $agent.Command) { continue }
        if (-not (Ask "$($agent.Name) is not installed. Do you want to install it?" "n")) { continue }
        # In its own process, so an installer that exits cannot close this window.
        powershell -NoProfile -ExecutionPolicy Bypass -Command "irm $($agent.Url) | iex"
        if ($LASTEXITCODE -ne 0) { Write-Warning "Could not install $($agent.Name)." }
    }
    if (-not (Have "opencode")) {
        Write-Host "OpenCode (opencode) has no installer for Windows; see https://opencode.ai/docs/"
    }

    Say "Installed. Open a new terminal and run: plumcode"
} -Options $args -ScriptDir $PSScriptRoot
