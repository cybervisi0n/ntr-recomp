$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$root = Join-Path $PSScriptRoot 'msys64'
if (!(Test-Path -LiteralPath $root)) {
    $url = 'https://github.com/msys2/msys2-installer/releases/latest/download/msys2-base-x86_64-latest.tar.xz'
    $archive = New-TemporaryFile
    try {
        Invoke-WebRequest -UseBasicParsing -Uri $url -OutFile $archive.FullName
        tar.exe -xf $archive.FullName -C $PSScriptRoot
        if ($LASTEXITCODE -ne 0) { throw 'Failed to extract MSYS2.' }
    } finally {
        Remove-Item -LiteralPath $archive.FullName
    }
} elseif (!(Test-Path -LiteralPath "$root\usr\bin\pacman.exe")) {
    throw "Existing $root is not a complete MSYS2 installation."
}

# A core update can require a fresh shell before the remaining packages.
foreach ($command in 'pacman -Syu --noconfirm', 'pacman -Syu --noconfirm', 'bash tools/setup_msys2.sh') {
    & "$PSScriptRoot\Launch_MSys2.ps1" $command
    if ($LASTEXITCODE -ne 0) { throw "MSYS2 setup failed running $command" }
}
