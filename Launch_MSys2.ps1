param([string]$Command)

$ErrorActionPreference = 'Stop'
$bash = Join-Path $PSScriptRoot 'msys64\usr\bin\bash.exe'
if (!(Test-Path -LiteralPath $bash)) {
    throw 'Run .\Install_MSys2.ps1 first.'
}

$oldSystem = $env:MSYSTEM
$oldHere = $env:CHERE_INVOKING
Push-Location -LiteralPath $PSScriptRoot
try {
    $env:MSYSTEM = 'UCRT64'
    $env:CHERE_INVOKING = '1'
    if ($Command) {
        & $bash -lc $Command
    } else {
        & $bash -li
    }
    $status = $LASTEXITCODE
} finally {
    Pop-Location
    $env:MSYSTEM = $oldSystem
    $env:CHERE_INVOKING = $oldHere
}
exit $status
