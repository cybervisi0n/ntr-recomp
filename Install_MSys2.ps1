$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$root = Join-Path $PSScriptRoot 'msys64'
if (!(Test-Path -LiteralPath $root)) {
    $url = 'https://github.com/msys2/msys2-installer/releases/download/2026-12-16/msys2-base-x86_64-20261216.tar.xz'
    $sha256 = '4fc0648206189b7a97146dcd52ab305e26f64475910d7933f2e905d3d5c2b702'
    $archive = New-TemporaryFile
    try {
        Invoke-WebRequest -UseBasicParsing -Uri $url -OutFile $archive.FullName
        if ((Get-FileHash -LiteralPath $archive.FullName -Algorithm SHA256).Hash -ne $sha256) {
            throw 'MSYS2 archive checksum mismatch.'
        }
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
