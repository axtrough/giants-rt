# Gets everything ready and builds the game: tools, libraries, disc, game code. Safe to run again: it does only what is
# missing. Usage: setup.bat [disc.iso or folder]
param([string]$Disc)
$ErrorActionPreference = 'Stop'
Set-Location (Split-Path $PSScriptRoot)

function Step($text) { Write-Host "`n== $text" -ForegroundColor Yellow }
function Stop-Setup($text) { Write-Host "`n$text" -ForegroundColor Red; exit 1 }
function Invoke-Native($what, [scriptblock]$run) {
    & $run
    if ($LASTEXITCODE) { Stop-Setup "$what failed (code $LASTEXITCODE). What went wrong is above." }
}

Step '1/5 Tools'
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
# What is missing, as name and winget's id. Sets $vs and $python on the way.
function Find-Missing {
    # Tools installed a moment ago are only in the registry's PATH, not in this window's.
    $env:PATH = (@($env:PATH) + ('Machine', 'User' | ForEach-Object { [Environment]::GetEnvironmentVariable('PATH', $_) })) -join ';'
    $script:vs = if (Test-Path $vswhere) { & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath }
    if ($vs) { $env:PATH += ";$vs\VC\Tools\Llvm\x64\bin" } else { , @('Visual Studio Build Tools (C++), several GB', 'Microsoft.VisualStudio.2022.BuildTools') }
    $env:PATH += ";$env:ProgramFiles\LLVM\bin"
    foreach ($tool in @(@('git', 'Git.Git'), @('cmake', 'Kitware.CMake'), @('ninja', 'Ninja-build.Ninja'), @('clang', 'LLVM.LLVM'))) {
        if (-not (Get-Command $tool[0] -ErrorAction SilentlyContinue)) { , $tool }
    }
    # One that starts: Windows has a python.exe and python3.exe of its own that only open the Store, and CMake would take those.
    $script:python = Get-Command python -All -CommandType Application -ErrorAction SilentlyContinue | ForEach-Object Source | Where-Object {
        try { (& $_ -c 'import sys; print(sys.version_info[0])' 2>$null) -eq '3' } catch { $false }
    } | Select-Object -First 1
    if (-not $python) { , @('python', 'Python.Python.3.13') }
}
$missing = @(Find-Missing)
if ($missing) {
    Write-Host ("Missing, all free:`n - " + (($missing | ForEach-Object { $_[0] }) -join "`n - "))
    if (-not (Get-Command winget -ErrorAction SilentlyContinue)) { Stop-Setup 'Windows cannot install them by itself here: get "App Installer" from the Microsoft Store, then open setup.bat again.' }
    if ((Read-Host 'Install them now? You accept their licences with it; Windows asks for permission. y/n') -ne 'y') { Stop-Setup 'Nothing installed.' }
    foreach ($tool in $missing) {
        Write-Host "`n$($tool[0])"
        $extra = if ($tool[1] -like '*BuildTools') { '--override', '--passive --wait --norestart --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended' } else { @() }
        winget install -e --id $tool[1] --source winget --accept-package-agreements --accept-source-agreements @extra
    }
    $missing = @(Find-Missing)  # looking again says more than winget's exit codes
    if ($missing) { Stop-Setup ("Still missing: " + (($missing | ForEach-Object { $_[0] }) -join ', ') + '. Restart the PC and open setup.bat again.') }
}
function Test-DeveloperMode { (Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\AppModelUnlock' -ErrorAction SilentlyContinue).AllowDevelopmentWithoutDevLicense -eq 1 }
if (-not (Test-DeveloperMode)) {
    Write-Host 'One library needs Windows'' Developer Mode (symbolic links). You can turn it off again after the build.'
    Start-Process 'ms-settings:developers'
    Read-Host 'Turn "Developer Mode" on in the window that opened, then press Enter here' | Out-Null
    if (-not (Test-DeveloperMode)) { Stop-Setup 'Developer Mode is still off. Turn it on and open setup.bat again.' }
}
# The compiler's own settings, as in Visual Studio's command prompt.
cmd /c "`"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul && set" | ForEach-Object {
    if ($_ -match '^([^=]+)=(.*)$') { Set-Item "env:$($Matches[1])" $Matches[2] }
}
Write-Host 'All there.'

Step '2/5 Your disc'
if ($Disc -or -not (Test-Path rom\default.xex)) {
    if (-not $Disc) { $Disc = Read-Host 'Drop your disc here (the .iso, or the folder with default.xex) and press Enter' }
    $Disc = $Disc.Trim().Trim('"')
    if (-not $Disc -or -not (Test-Path -LiteralPath $Disc)) { Stop-Setup "Not found: $Disc" }
    if ((Get-Item -LiteralPath $Disc).PSIsContainer) {
        if (-not (Test-Path -LiteralPath "$Disc\default.xex") -and (Test-Path -LiteralPath "$Disc\rom\default.xex")) { $Disc = "$Disc\rom" }
        if (-not (Test-Path -LiteralPath "$Disc\default.xex")) { Stop-Setup "No default.xex in $Disc" }
        robocopy $Disc rom /E /NFL /NDL /NJH /NJS /NP
        if ($LASTEXITCODE -ge 8) { Stop-Setup 'Copying the disc failed.' }
    } else {
        Invoke-Native 'Unpacking the disc' { & installer\extract-xiso.exe -d rom $Disc }
    }
}
$known = Get-Content docs\game\default.xex.sha256 | Where-Object { $_ -match '^[0-9a-f]{64}' } | ForEach-Object { $_.Substring(0, 64) }
if ((Get-FileHash rom\default.xex -Algorithm SHA256).Hash.ToLower() -notin $known) {
    Stop-Setup 'This is another version of the game: only the European or North American Xbox 360 disc works.'
}
Write-Host 'The right version.'

Step "3/5 AMD's FSR libraries (optional: smoother edges, calmer light)"
$fsr = 'thirdparty\fidelityfx\bin'
$libraries = @{
    'amd_fidelityfx_loader_dx12.dll'         = 'e2191d3c0828be45eb8affd4e3ec0378f2293adc345b772a7170edcf3b021ecb'
    'amd_fidelityfx_upscaler_dx12.dll'       = 'aad4fccccb29084a655f9a4f9f613bd22c8c03fb4a0f8840148cc6543b4ccace'
    'amd_fidelityfx_denoiser_dx12.dll'       = '4ca5182d5c8a855441e0c82673716e4776f9afcfadfdb4225d2fc6113b0f853c'
    'amd_fidelityfx_framegeneration_dx12.dll' = 'e6843252f58b0341a0d80f6a20bc0d840643ee95bc48c22cac08745344577bb6'
    'amd_fidelityfx_radiancecache_dx12.dll'  = 'c87394ebf928e681cd66bea3a3a90e9ce43d0b8682fc8a404ba4512b38d88f50'
}
$wanted = @($libraries.Keys | Where-Object { -not (Test-Path "$fsr\$_") })
if (-not $wanted) {
    Write-Host 'All there.'
} elseif ((Read-Host 'Download them from AMD on GitHub (97 MB, FidelityFX SDK 2.4.0)? y/n') -eq 'y') {
    New-Item -ItemType Directory -Force $fsr | Out-Null
    [Net.ServicePointManager]::SecurityProtocol = 'Tls12'
    $ProgressPreference = 'SilentlyContinue'  # its bar makes downloads many times slower
    foreach ($name in $wanted) {
        Invoke-WebRequest "https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/raw/v2.4.0/Kits/FidelityFX/signedbin/$name" -OutFile "$fsr\$name.part" -UseBasicParsing
        if ((Get-FileHash "$fsr\$name.part" -Algorithm SHA256).Hash -ne $libraries[$name]) {
            Remove-Item "$fsr\$name.part"
            Stop-Setup "$name came damaged. Run setup.bat again."
        }
        Move-Item "$fsr\$name.part" "$fsr\$name"
        Write-Host "  $name"
    }
}

Step '4/5 Libraries (a while the first time; nothing more is asked from here on)'
# From the ZIP there is no git folder yet, and only git gets the libraries (and later updates).
if (-not (Test-Path .git)) { Invoke-Native 'Preparing the folder' { git init -q -b main } }
if (-not (git for-each-ref refs/heads)) {
    if (-not (git remote)) { Invoke-Native 'Preparing the folder' { git remote add origin https://github.com/axtrough/giants-rt.git } }
    Invoke-Native 'Getting the code' { git fetch -q --depth 1 origin main }
    Invoke-Native 'Getting the code' { git checkout -q -f -B main --track origin/main }
}
Invoke-Native 'Getting the libraries' { git -c core.symlinks=true -c core.longpaths=true submodule update --init --recursive --jobs 8 }

Step '5/5 Building (long the first time)'
$preset = 'win-amd64-release'
$env:PATH += ";$PWD\bin"
Invoke-Native 'Preparing the build' { cmake --preset $preset "-DPYTHON_EXECUTABLE=$python" "-DPython3_EXECUTABLE=$python" }
if (-not (Test-Path generated\default\codegen.stamp)) {
    # The tool that turns the game's code into C++ needs this library beside it.
    Invoke-Native 'Building the recompiler' { cmake --build --preset $preset --target amd_fidelityfx_dx12 }
    Invoke-Native "Turning the game's code into C++" { cmake --build --preset $preset --target giantsrecomp_codegen }
    Invoke-Native 'Preparing the build' { cmake --preset $preset "-DPYTHON_EXECUTABLE=$python" "-DPython3_EXECUTABLE=$python" }
}
Invoke-Native 'Building' { cmake --build --preset $preset }
Write-Host "`nDone. Start the game with play.bat. Settings: F4 in the game." -ForegroundColor Green
