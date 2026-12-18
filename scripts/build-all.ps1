$ErrorActionPreference = "Stop"
if (-not (Get-Command clang-cl.exe -ErrorAction SilentlyContinue)) {
    $llvm = Join-Path $env:ProgramFiles "LLVM\bin"
    if (-not (Test-Path (Join-Path $llvm "clang-cl.exe"))) { throw "Install LLVM clang-cl to build BeFM" }
    $env:Path = "$llvm;$env:Path"
}
$root = Split-Path -Parent $PSScriptRoot
$mod = "BeFM"
$release = Join-Path $root "build\windows\x64\release"
$stage = Join-Path $root ("build\package-" + [guid]::NewGuid().ToString("N"))

function Invoke-VoiceBuild {
    & xmake @args
    if ($LASTEXITCODE -ne 0) { throw "xmake $args failed ($LASTEXITCODE)" }
}

function New-VoicePackage([string]$side) {
    $directory = Join-Path $stage "$side\$mod"
    New-Item -ItemType Directory -Force -Path $directory | Out-Null
    Copy-Item -LiteralPath "$release\$mod.dll", "$root\manifest.json" -Destination $directory
    Copy-Item -Recurse -LiteralPath "$root\notices" -Destination $directory
    Copy-Item -LiteralPath "$root\LICENSE.md", "$root\COPYING.md", "$root\THIRD_PARTY_NOTICES.md" -Destination $directory
    Copy-Item -Recurse -LiteralPath "$root\assets\lang" -Destination $directory
    if ($side -eq "client") {
        Copy-Item -LiteralPath "$release\BeFM-Capture.exe", "$release\OpenAL32.dll" -Destination $directory
        Copy-Item -Recurse -LiteralPath "$root\assets\icons" -Destination $directory
    }
    & python "$root/scripts/check-package.py" $directory
    if ($LASTEXITCODE) { throw "Package privacy check failed" }
    Compress-Archive -LiteralPath $directory -DestinationPath "$stage\$mod-$side.zip"
}

Push-Location $root
try {
    Write-Host "=== [1/4] Testing core, client audio, server and relay ===" -ForegroundColor Cyan
    Invoke-VoiceBuild f -y -m release --target_type=client
    Invoke-VoiceBuild build svc-tests
    Invoke-VoiceBuild run svc-tests

    Write-Host "=== [2/4] Building relay ===" -ForegroundColor Cyan
    Invoke-VoiceBuild build BeFM-Relay
    New-Item -ItemType Directory -Force -Path "$stage\relay" | Out-Null
    Copy-Item -Recurse -LiteralPath "$root\notices" -Destination "$stage\relay"
    Copy-Item -LiteralPath "$root\LICENSE.md", "$root\COPYING.md", "$root\THIRD_PARTY_NOTICES.md" -Destination "$stage\relay"
    Copy-Item -LiteralPath "$release\BeFM-Relay.exe" -Destination "$stage\relay"

    Write-Host "=== [3/4] Building client ===" -ForegroundColor Cyan
    Invoke-VoiceBuild build $mod
    New-VoicePackage client

    Write-Host "=== [4/4] Building server ===" -ForegroundColor Cyan
    Invoke-VoiceBuild f -y -m release --target_type=server
    Invoke-VoiceBuild build $mod
    New-VoicePackage server
    if ((Get-FileHash "$stage\client\$mod\$mod.dll").Hash -eq (Get-FileHash "$stage\server\$mod\$mod.dll").Hash) {
        throw "Client and server binaries are identical"
    }

    # Catch accidentally static or eager OpenAL linkage before staging a release.
    $imports = & llvm-readobj.exe --coff-imports "$stage\client\BeFM\BeFM.dll"
    if ($LASTEXITCODE -or ($imports -join "`n") -notmatch 'DelayImport \{\s+Name: OpenAL32\.dll') {
        throw "OpenAL32 must be a delay-loaded client dependency"
    }
    # Publish only after all targets pass. Preserve existing local configuration files.
    New-Item -ItemType Directory -Force -Path "$root\dist" | Out-Null
    Copy-Item -Recurse -Force -Path "$stage\*" -Destination "$root\dist"
    Write-Host "Packages written to $root\dist" -ForegroundColor Green
} finally {
    Pop-Location
    if ((Split-Path -Parent $stage) -eq (Join-Path $root "build") -and (Test-Path -LiteralPath $stage)) {
        Remove-Item -Recurse -Force -LiteralPath $stage
    }
}
