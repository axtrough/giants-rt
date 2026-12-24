# Makes HD textures and material maps out of the disc that setup.bat unpacked. Usage: hd_textures.bat [level ...]
param([Parameter(ValueFromRemainingArguments)][string[]]$Levels)
$ErrorActionPreference = 'Stop'
Set-Location (Split-Path $PSScriptRoot)

function Stop-Here($text) { Write-Host "`n$text" -ForegroundColor Red; exit 1 }
function Invoke-Native($what, [scriptblock]$run) {
    & $run
    if ($LASTEXITCODE) { Stop-Here "$what failed (code $LASTEXITCODE). What went wrong is above." }
}

$program = 'out\build\win-amd64-release'
$game = "$program\rom"
if (-not (Test-Path "$game\default.xex")) { Stop-Here 'Open setup.bat first: it builds the game and unpacks your disc.' }
$free = (Get-PSDrive (Get-Location).Drive.Name).Free / 1GB
if (-not $Levels -and $free -lt 40 -and -not (Test-Path "$program\texture_packs\hd\textures")) {
    Stop-Here "The whole game needs about 40 GB of free space; there are $([int]$free) GB."
}
$work = 'out\hd'
New-Item -ItemType Directory -Force $work, tools\texture_pack\models | Out-Null

Write-Host 'Getting ready' -ForegroundColor Yellow
$python = "$work\python\Scripts\python.exe"
if (-not (Test-Path "$work\python\ready")) {
    $found = Get-Command python -All -CommandType Application -ErrorAction SilentlyContinue | ForEach-Object Source | Where-Object {
        try { (& $_ -c 'import sys; print(sys.version_info[0])' 2>$null) -eq '3' } catch { $false }
    } | Select-Object -First 1
    if (-not $found) { Stop-Here 'Python is missing: open setup.bat, it installs it.' }
    Invoke-Native 'Preparing Python' { & $found -m venv "$work\python" }
    Invoke-Native 'Getting the Python packages' { & $python -m pip install -q --disable-pip-version-check onnxruntime-directml==1.24.4 numpy pillow }
    New-Item -ItemType File "$work\python\ready" | Out-Null
}
# PBRify by Kim2091 (CC0), as tools/texture_pack/export.py makes it ready.
$networks = @{
    'pbrify_v3.onnx'     = '21908876b157447e08669dc5c77a4cd48bd23d555814afb71f14b4fd3b8f3267'
    'pbrify_normal.onnx' = 'c014611088a93343ce50d33eb36ce11bff2ccc20d9a66bbb6a620f9a011d53f2'
}
[Net.ServicePointManager]::SecurityProtocol = 'Tls12'
$ProgressPreference = 'SilentlyContinue'  # its bar makes downloads many times slower
foreach ($name in $networks.Keys) {
    $file = "tools\texture_pack\models\$name"
    if (Test-Path $file) { continue }
    Invoke-WebRequest "https://github.com/axtrough/giants-rt/releases/download/networks-1/$name" -OutFile "$file.part" -UseBasicParsing
    if ((Get-FileHash "$file.part" -Algorithm SHA256).Hash -ne $networks[$name]) {
        Remove-Item "$file.part"
        Stop-Here "$name came damaged. Open hd_textures.bat again."
    }
    Move-Item "$file.part" $file
}
if (-not (Test-Path "$work\extract.exe") -or -not (Test-Path tools\texture_pack\to_dds.exe)) {
    $vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    cmd /c "`"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul && set" | ForEach-Object {
        if ($_ -match '^([^=]+)=(.*)$') { Set-Item "env:$($Matches[1])" $Matches[2] }
    }
    $env:PATH += ";$vs\VC\Tools\Llvm\x64\bin;$env:ProgramFiles\LLVM\bin"
    $maps = 'tools\material_maps'
    Invoke-Native 'Building the unpacker' { clang++ -std=c++20 -O2 -D_CRT_SECURE_NO_WARNINGS "-I$maps" "-I$maps\alchemy" "$maps\extract.cpp" "$maps\alchemy\iga_archive.cpp" "$maps\alchemy\igz_scene.cpp" "$maps\alchemy\lzma_decoder.cpp" -o "$work\extract.exe" }
    Invoke-Native 'Building the texture writer' { clang++ -std=c++20 -O2 -D_CRT_SECURE_NO_WARNINGS tools\texture_pack\to_dds.cpp -o tools\texture_pack\to_dds.exe }
}
Invoke-Native 'Making the textures' { & $python tools\texture_pack\whole_game.py $game $program $work @Levels }
Write-Host "`nDone. The game uses them from its next start; F1 switches between them and the game's own." -ForegroundColor Green
