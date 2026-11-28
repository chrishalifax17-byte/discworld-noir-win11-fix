<#
.SYNOPSIS
  Builds AI-upscaled HD backgrounds for the patched Discworld Noir from YOUR installed game.

.DESCRIPTION
  1. noir_extract   - pulls the 640x432 background paintings out of the scene files
  2. Real-ESRGAN    - upscales them 4x on your graphics card (realesrgan-x4plus model)
  3. make_index.py  - writes <GameDir>\remaster\ (index.bin, sd\*.png, hd\*.png)

  The patched game picks these up automatically; F12 toggles them in game.
  Takes about 40 minutes on a modern GPU and about 1.1 GB of disk space.

.PARAMETER GameDir      Folder containing tin3_dxd.exe (e.g. C:\DiscNoir)
.PARAMETER RealEsrgan   Path to realesrgan-ncnn-vulkan.exe (from
                        https://github.com/xinntao/Real-ESRGAN/releases, v0.2.5.0)
.PARAMETER Extractor    Path to noir_extract.exe (build with:
                        gcc -O2 -static -o noir_extract.exe noir_extract.c -lz)
.PARAMETER WorkDir      Scratch folder for the extracted and upscaled PNGs
#>
param(
  [Parameter(Mandatory = $true)][string]$GameDir,
  [Parameter(Mandatory = $true)][string]$RealEsrgan,
  [Parameter(Mandatory = $true)][string]$Extractor,
  [string]$WorkDir = (Join-Path $env:TEMP "noir-hd-work")
)
$ErrorActionPreference = "Stop"
$sd = Join-Path $WorkDir "sd"
$hd = Join-Path $WorkDir "hd"
New-Item -ItemType Directory -Force $sd, $hd | Out-Null

Write-Host "1/3 Extracting backgrounds..."
& $Extractor $GameDir $sd
if ($LASTEXITCODE -ne 0) { throw "noir_extract failed" }

Write-Host "2/3 Upscaling with Real-ESRGAN (this takes a while)..."
& $RealEsrgan -i $sd -o $hd -n realesrgan-x4plus -s 4 -f png
if ($LASTEXITCODE -ne 0) { throw "Real-ESRGAN failed" }

Write-Host "3/3 Packaging into $GameDir\remaster ..."
& py -3 (Join-Path $PSScriptRoot "make_index.py") $sd $hd $GameDir
if ($LASTEXITCODE -ne 0) { throw "make_index.py failed" }
Write-Host "Done. Start the game; press F12 to toggle HD backgrounds."
