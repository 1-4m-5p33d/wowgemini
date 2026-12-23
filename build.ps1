param([string]$Zig = 'zig')

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$build = Join-Path $root '.build'
$output = Join-Path $build 'link'
$dist = Join-Path $root 'dist'
New-Item -ItemType Directory -Force $build, $output, $dist | Out-Null

$json = Join-Path $build 'json.hpp'
$jsonHash = 'AAF127C04CB31C406E5B04A63F1AE89369FCCDE6D8FA7CDDA1ED4F32DFC5DE63'
if (!(Test-Path -LiteralPath $json) -or (Get-FileHash -LiteralPath $json).Hash -ne $jsonHash) {
    $download = "$json.download"
    Invoke-WebRequest -Uri 'https://raw.githubusercontent.com/nlohmann/json/v3.12.0/single_include/nlohmann/json.hpp' -OutFile $download
    if ((Get-FileHash -LiteralPath $download).Hash -ne $jsonHash) {
        throw 'The downloaded JSON header did not match its expected SHA-256.'
    }
    Move-Item -Force -LiteralPath $download -Destination $json
}

Push-Location $root
try {
    & $Zig rc /fo '.build/wowgemini.res' 'wowgemini.rc'
    if ($LASTEXITCODE -ne 0) { throw 'Resource compilation failed.' }
    & $Zig 'c++' -target x86_64-windows-gnu -std=c++20 -Os -s -municode '-Wl,--subsystem,windows' `
        -Wall -Wextra -Wno-unused-command-line-argument -DNOMINMAX -isystem .build `
        wowgemini.cpp gemini.cpp settings.cpp .build/wowgemini.res `
        -luser32 -lgdi32 -lshell32 -ladvapi32 -lwinmm -lwinhttp -lcrypt32 -o .build/link/WowGemini.exe
    if ($LASTEXITCODE -ne 0) { throw 'C++ compilation failed.' }
    $exe = Join-Path $output 'WowGemini.exe'
    $header = [IO.File]::ReadAllBytes($exe)
    $peOffset = [BitConverter]::ToInt32($header, 60)
    if ([BitConverter]::ToUInt16($header, $peOffset + 92) -ne 2) {
        throw 'WowGemini must use the Windows GUI subsystem so it can run without a console.'
    }
    Copy-Item -LiteralPath $exe -Destination $dist -Force
    Get-Item -LiteralPath (Join-Path $dist 'WowGemini.exe') | Select-Object FullName, Length
} finally {
    Pop-Location
}
