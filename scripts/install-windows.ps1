param(
    [string]$BuildDir = "$PSScriptRoot\..\build",
    [string]$MsysRoot = "C:\Users\hamid\msys64",
    [switch]$SkipProgramFiles
)

$ErrorActionPreference = "Stop"
$ucrtBin = Join-Path $MsysRoot "ucrt64\bin"
$usrBin  = Join-Path $MsysRoot "usr\bin"

Write-Host "==> Stopping any running nexa-assistant instances..."
Get-Process -Name "nexa-assistant","nexa-phone" -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Sleep -Milliseconds 600

$stage = Join-Path $env:LOCALAPPDATA "Programs\Nexa Assistant"
if (Test-Path $stage) {
    Remove-Item -Recurse -Force $stage
}
New-Item -ItemType Directory -Force -Path $stage | Out-Null

$exeSrc   = Join-Path $BuildDir "nexa-assistant.exe"
$phoneSrc = Join-Path $BuildDir "nexa-phone.exe"
if (!(Test-Path $exeSrc)) {
    throw "Built binary not found at $exeSrc — run cmake --build build first."
}

Write-Host "==> Staging executables, built shared libraries, and OpenSSL runtime into $stage..."
Copy-Item $exeSrc -Destination $stage -Force
if (Test-Path $phoneSrc) { Copy-Item $phoneSrc -Destination $stage -Force }

Get-ChildItem -Path $BuildDir -Recurse -Filter "*.dll" -ErrorAction SilentlyContinue |
    Where-Object { $_.FullName -notlike "*\tests\*" -and $_.FullName -notlike "*\CMakeFiles\*" } |
    ForEach-Object {
        $dest = Join-Path $stage $_.Name
        if (!(Test-Path $dest)) { Copy-Item $_.FullName -Destination $dest -Force }
    }

foreach ($extra in @("openssl.exe", "libssl-3-x64.dll", "libcrypto-3-x64.dll", "Qt6Svg.dll")) {
    $p = Join-Path $ucrtBin $extra
    if (Test-Path $p) { Copy-Item $p -Destination $stage -Force }
}

$progFiles = "C:\Program Files\Nexa Assistant"
foreach ($sub in @("engines", "certs", "LICENSE", "THIRD_PARTY_NOTICES.md", "README.md")) {
    $src = Join-Path $progFiles $sub
    if (Test-Path $src) {
        Copy-Item $src -Destination (Join-Path $stage $sub) -Recurse -Force
    }
}

Write-Host "==> Running windeployqt6..."
$env:PATH = "$ucrtBin;$usrBin;$env:PATH"
& (Join-Path $ucrtBin "windeployqt6.exe") --release --no-translations --no-opengl-sw --no-system-d3d-compiler (Join-Path $stage "nexa-assistant.exe")
$osslPlugin = Join-Path $MsysRoot "ucrt64\share\qt6\plugins\tls\qopensslbackend.dll"
if (Test-Path $osslPlugin) {
    Copy-Item $osslPlugin -Destination (Join-Path $stage "tls\qopensslbackend.dll") -Force
}

Write-Host "==> Resolving all transitive MinGW/UCRT64 DLL dependencies..."
$lddExe = Join-Path $usrBin "ldd.exe"
$copied = @{}
$pass = 0
do {
    $added = 0
    $pass++
    $binaries = Get-ChildItem -Path $stage -Recurse -Include "*.exe","*.dll" |
        Where-Object { $_.FullName -notlike "*\engines\*" }
    foreach ($bin in $binaries) {
        $lines = & $lddExe $bin.FullName 2>$null
        foreach ($line in $lines) {
            if ($line -match "=>\s+/ucrt64/bin/([^\s]+)\s+") {
                $dllName = $Matches[1]
                $destDll = Join-Path $stage $dllName
                $srcDll  = Join-Path $ucrtBin $dllName
                if (!(Test-Path $destDll) -and (Test-Path $srcDll) -and !$copied.ContainsKey($dllName)) {
                    Copy-Item $srcDll -Destination $destDll -Force
                    $copied[$dllName] = $true
                    $added++
                }
            }
        }
    }
} while ($added -gt 0 -and $pass -lt 5)

Write-Host "==> Verifying standalone bundle under clean Windows PATH..."
$cleanCheck = powershell -NoProfile -Command "`$env:PATH = 'C:\Windows\System32;C:\Windows'; & '$stage\nexa-assistant.exe' --version; exit `$LASTEXITCODE"
if ($LASTEXITCODE -ne 0) {
    throw "Standalone verification failed with exit code $LASTEXITCODE"
}
Write-Host "    Verified: $cleanCheck"

$installedExe = Join-Path $stage "nexa-assistant.exe"

if (!$SkipProgramFiles -and (Test-Path $progFiles)) {
    Write-Host "==> Updating $progFiles (Windows UAC prompt may appear)..."
    $elevScript = @"
`$ErrorActionPreference = 'Stop'
Get-Process -Name 'nexa-assistant','nexa-phone' -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Sleep -Milliseconds 400
Get-ChildItem '$progFiles' | Where-Object { `$_.Name -notin @('uninstall.exe','engines','certs','LICENSE','THIRD_PARTY_NOTICES.md') } | Remove-Item -Recurse -Force
Copy-Item -Path '$stage\*' -Destination '$progFiles' -Recurse -Force
"@
    $encoded = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($elevScript))
    try {
        Start-Process -FilePath "powershell.exe" -ArgumentList "-NoProfile","-EncodedCommand",$encoded -Verb RunAs -Wait
    } catch {
        Write-Warning "UAC elevation skipped or canceled: $($_.Exception.Message)"
    }

    $pfExe = Join-Path $progFiles "nexa-assistant.exe"
    if ((Test-Path $pfExe) -and ((Get-FileHash $pfExe).Hash -eq (Get-FileHash $installedExe).Hash)) {
        $installedExe = $pfExe
        Write-Host "==> Updated $progFiles successfully."
    } else {
        Write-Host "==> Using per-user installation at $stage."
    }
}

$lnkPath = Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs\Nexa Assistant\Nexa Assistant.lnk"
$lnkDir  = Split-Path -Parent $lnkPath
if (!(Test-Path $lnkDir)) { New-Item -ItemType Directory -Force -Path $lnkDir | Out-Null }
$wsh = New-Object -ComObject WScript.Shell
$sc  = $wsh.CreateShortcut($lnkPath)
$sc.TargetPath       = $installedExe
$sc.WorkingDirectory = Split-Path -Parent $installedExe
$sc.Description      = "Nexa — Mission Control AI Assistant"
$sc.Save()
Write-Host "==> Updated Start Menu shortcut -> $installedExe"
Write-Output "INSTALLED_EXE=$installedExe"
