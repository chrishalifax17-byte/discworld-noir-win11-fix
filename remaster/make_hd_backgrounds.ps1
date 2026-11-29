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
  Menus and other 2D art (-Art):
    7. noir_extract --sprites - pulls every 2D picture out of the game files
    8. Real-ESRGAN    - upscales the chosen ones 4x, one at a time (realesrgan-x4plus)
    9. copies them to <GameDir>\remaster\sprites\ (sd\, hd\), named by image handle

  The patched game picks these up automatically; F12 toggles them in game.
  Backgrounds: ~40 min, ~1.1 GB.  Cutscenes: ~45 min, ~7 GB.
  Menu art: ~1 hour, ~250 MB.  All 2D art (-ArtSources *): several hours.

.PARAMETER GameDir      Folder containing tin3_dxd.exe (e.g. C:\DiscNoir)
.PARAMETER RealEsrgan   Path to realesrgan-ncnn-vulkan.exe (Real-ESRGAN v0.2.5.0 release)
.PARAMETER Extractor    Path to noir_extract.exe  (gcc -O2 -static -o noir_extract.exe noir_extract.c -lz)
.PARAMETER BmvDecoder   Path to bmv_extract.exe   (gcc -O2 -static -o bmv_extract.exe bmv_extract.c -lz)
.PARAMETER Movies       Also build HD cutscenes
.PARAMETER Art          Also build HD menu art (title screen layers, notebook entries)
.PARAMETER ArtSources   Game files whose pictures -Art upscales (default: the menus);
                        "*" for every 2D picture in the game
.PARAMETER DetailModel  Optional second Real-ESRGAN model for the backgrounds (e.g.
                        ultrasharp-4x, from Upscayl's ncnn models, put in Real-ESRGAN's
                        models folder). Its result is blended 50/50 with realesrgan-x4plus:
                        x4plus alone smooths painted texture, UltraSharp alone is noisy.
.PARAMETER WorkDir      Scratch folder for the extracted and upscaled images
#>
param(
  [Parameter(Mandatory = $true)][string]$GameDir,
  [Parameter(Mandatory = $true)][string]$RealEsrgan,
  [Parameter(Mandatory = $true)][string]$Extractor,
  [string]$BmvDecoder = "",
  [switch]$Movies,
  [switch]$Art,
  [string[]]$ArtSources = @("dw3.scn", "title.scn", "english.scn"),
  [string]$DetailModel = "",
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
if ($DetailModel) {
  $hd2 = Join-Path $WorkDir "hd_detail"
  New-Item -ItemType Directory -Force $hd2 | Out-Null
  Step "Upscaling backgrounds again with $DetailModel..."
  & $RealEsrgan -i $sd -o $hd2 -n $DetailModel -s 4 -f png
  if ($LASTEXITCODE -ne 0) { throw "Real-ESRGAN ($DetailModel) failed" }
  Step "Blending the two upscales 50/50..."
  Add-Type -AssemblyName System.Drawing
  foreach ($f in Get-ChildItem (Join-Path $hd "*.png")) {
    $d = Join-Path $hd2 $f.Name
    if (-not (Test-Path $d)) { continue }
    $a = [System.Drawing.Image]::FromFile($f.FullName); $b = [System.Drawing.Image]::FromFile($d)
    $c = New-Object System.Drawing.Bitmap $a.Width, $a.Height, ([System.Drawing.Imaging.PixelFormat]::Format24bppRgb)
    $g = [System.Drawing.Graphics]::FromImage($c)
    $g.DrawImage($a, 0, 0, $a.Width, $a.Height)
    $cm = New-Object System.Drawing.Imaging.ColorMatrix; $cm.Matrix33 = 0.5
    $ia = New-Object System.Drawing.Imaging.ImageAttributes; $ia.SetColorMatrix($cm)
    $g.DrawImage($b, (New-Object System.Drawing.Rectangle 0, 0, $a.Width, $a.Height), 0, 0, $b.Width, $b.Height,
                 [System.Drawing.GraphicsUnit]::Pixel, $ia)
    $g.Dispose(); $a.Dispose(); $b.Dispose()
    $c.Save($f.FullName, [System.Drawing.Imaging.ImageFormat]::Png); $c.Dispose()
  }
}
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
if ($Art) {
  $asd = Join-Path $WorkDir "art_all"
  $ahd = Join-Path $WorkDir "art_hd"
  New-Item -ItemType Directory -Force $asd, $ahd | Out-Null
  Step "Extracting 2D pictures..."
  & $Extractor --sprites $GameDir $asd
  if ($LASTEXITCODE -ne 0) { throw "noir_extract --sprites failed" }
  $list = Get-Content (Join-Path $asd "sprites.json") -Raw | ConvertFrom-Json
  if ($ArtSources -notcontains "*") { $list = $list | Where-Object { $ArtSources -contains $_.source } }
  $outSd = Join-Path $GameDir "remaster\sprites\sd"
  $outHd = Join-Path $GameDir "remaster\sprites\hd"
  New-Item -ItemType Directory -Force $outSd, $outHd | Out-Null
  Step "Upscaling $(@($list).Count) pictures with Real-ESRGAN, one at a time..."
  foreach ($e in $list) {
    $src = Join-Path $asd $e.file
    $dst = Join-Path $ahd $e.file
    # One picture per run: batches of transparent images can exhaust video memory.
    $log = & $RealEsrgan -i $src -o $dst -n realesrgan-x4plus -s 4 2>&1 | Out-String
    if ($log -match "failed") { Write-Warning "Real-ESRGAN failed on $($e.file); skipped"; continue }
    Copy-Item $src $outSd -Force
    Copy-Item $dst $outHd -Force
  }
}
Write-Host "Done. Start the game; press F12 to toggle the AI-upscaled art."
