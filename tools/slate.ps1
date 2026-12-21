# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
# Slate task entry point: .\tools\slate.ps1 <task> [options]. `setup` installs the pinned toolchain.
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$lock = Get-Content (Join-Path $PSScriptRoot 'environment/toolchain.lock.json') -Raw | ConvertFrom-Json
$platform = $lock.platforms.'windows-x86_64'
$toolchain = if ($env:SLATE_TOOLCHAIN_DIR) { $env:SLATE_TOOLCHAIN_DIR } else { Join-Path (Split-Path $PSScriptRoot) '.toolchain' }
$python = Join-Path $toolchain $platform.toolPaths.python

if ($args.Count -gt 0 -and $args[0] -eq 'setup') {
    # The pinned Python runs the rest of setup, so it is the one package installed here.
    $package = $platform.packages | Where-Object { $_.id -like 'python-*' } | Select-Object -First 1
    $marker = Join-Path $toolchain ".packages/$($package.id)"
    $installed = (Test-Path $python) -and (Test-Path $marker) -and ((Get-Content $marker -Raw).Trim() -eq $package.sha256)
    if (-not $installed) {
        $archive = Join-Path $toolchain ".cache/$(Split-Path $package.url -Leaf)"
        New-Item -ItemType Directory -Force (Split-Path $archive) | Out-Null
        Write-Host "GET  $($package.id)"
        Invoke-WebRequest -UseBasicParsing -Uri $package.url -OutFile $archive
        if ((Get-FileHash $archive -Algorithm SHA256).Hash -ne $package.sha256) {
            Remove-Item $archive
            throw "SHA-256 mismatch for $($package.url)"
        }
        $destination = Join-Path $toolchain $package.destination
        if (Test-Path $destination) { Remove-Item $destination -Recurse -Force }
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        [IO.Compression.ZipFile]::ExtractToDirectory($archive, $destination)
        Remove-Item $archive
        New-Item -ItemType Directory -Force (Split-Path $marker) | Out-Null
        Set-Content $marker $package.sha256
    }
} elseif (-not (Test-Path $python)) {
    throw "The pinned toolchain is not installed. Run: .\tools\slate.ps1 setup"
}

& $python -I -S (Join-Path $PSScriptRoot 'slate.py') @args
exit $LASTEXITCODE
