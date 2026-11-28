<#
.SYNOPSIS
  Builds the AI-upscaled HD backgrounds (and optionally HD cutscenes) for the
  patched Discworld Noir from YOUR installed game.

.DESCRIPTION
  Backgrounds:
    1. noir_extract   - pulls the 640x432 background paintings out of the scene files
    2. Real-ESRGAN    - upscales them 4x on your graphics card (realesrgan-x4plus)
    3. make_index.py  - writes <GameDir>\remaster\ (index.bin, sd\, hd\)
  Cutscenes (-Movies):
    4. bmv_extract    - decodes every .bmv cutscene to frames + fingerprints
    5. Real-ESRGAN    - upscales the frames 2x (realesr-animevideov3, fast)
    6. make_movie_index.py - writes <GameDir>\remaster\ (movies.bin, movies\sd\, movies\hd\)

  The patched game picks these up automatically; F12 toggles them in game.
  Backgrounds: ~40 min, ~1.1 GB.  Cutscenes: ~45 min, ~7 GB.

.PARAMETER GameDir      Folder containing tin3_dxd.exe (e.g. C:\DiscNoir)
.PARAMETER RealEsrgan   Path to realesrgan-ncnn-vulkan.exe (Real-ESRGAN v0.2.5.0 release)
.PARAMETER Extractor    Path to noir_extract.exe  (gcc -O2 -static -o noir_extract.exe noir_extract.c -lz)
.PARAMETER BmvDecoder   Path to bmv_extract.exe   (gcc -O2 -static -o bmv_extract.exe bmv_extract.c -lz)
.PARAMETER Movies       Also build HD cutscenes
.PARAMETER WorkDir      Scratch folder for the extracted and upscaled images
#>
param(
  [Parameter(Mandatory = $true)][string]$GameDir,
  [Parameter(Mandatory = $true)][string]$RealEsrgan,
  [Parameter(Mandatory = $true)][string]$Extractor,
  [string]$BmvDecoder = "",
  [switch]$Movies,
  [string]$WorkDir = (Join-Path $env:TEMP "noir-hd-work")
)
$ErrorActionPreference = "Stop"
function Step($msg) { Write-Host $msg -ForegroundColor Cyan }

$sd = Join-Path $WorkDir "sd"
$hd = Join-Path $WorkDir "hd"
New-Item -ItemType Directory -Force $sd, $hd | Out-Null
Step "Extracting backgrounds..."
& $Extractor $GameDir $sd
if ($LASTEXITCODE -ne 0) { throw "noir_extract failed" }
Step "Upscaling backgrounds with Real-ESRGAN (this takes a while)..."
& $RealEsrgan -i $sd -o $hd -n realesrgan-x4plus -s 4 -f png
if ($LASTEXITCODE -ne 0) { throw "Real-ESRGAN failed" }
Step "Packaging backgrounds into $GameDir\remaster ..."
& py -3 (Join-Path $PSScriptRoot "make_index.py") $sd $hd $GameDir
if ($LASTEXITCODE -ne 0) { throw "make_index.py failed" }

if ($Movies) {
  if (-not $BmvDecoder) { throw "-Movies needs -BmvDecoder" }
  $msd = Join-Path $WorkDir "movies_sd"
  $mhd = Join-Path $WorkDir "movies_hd"
  New-Item -ItemType Directory -Force $msd, $mhd | Out-Null
  Step "Decoding cutscenes..."
  & (Join-Path $PSScriptRoot "extract_movies.ps1") -GameDir $GameDir -Decoder $BmvDecoder -OutDir $msd
  Step "Upscaling cutscene frames with Real-ESRGAN..."
  & $RealEsrgan -i $msd -o $mhd -n realesr-animevideov3 -s 2 -f jpg
  Step "Packaging cutscenes into $GameDir\remaster ..."
  & py -3 (Join-Path $PSScriptRoot "make_movie_index.py") $msd $mhd $GameDir
  if ($LASTEXITCODE -ne 0) { throw "make_movie_index.py failed" }
}
Write-Host "Done. Start the game; press F12 to toggle HD backgrounds/cutscenes."
