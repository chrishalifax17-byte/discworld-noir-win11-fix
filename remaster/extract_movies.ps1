<#
.SYNOPSIS
  Decodes every Discworld Noir cutscene (.bmv) to PNG frames + .sig fingerprints.
  Movies found on several CDs are only decoded once.
#>
param(
  [Parameter(Mandatory = $true)][string]$GameDir,
  [Parameter(Mandatory = $true)][string]$Decoder,     # bmv_extract.exe
  [Parameter(Mandatory = $true)][string]$OutDir
)
$ErrorActionPreference = "Stop"
New-Item -ItemType Directory -Force $OutDir | Out-Null
$seen = @{}
$total = 0
foreach ($f in Get-ChildItem $GameDir -Recurse -Include *.bmv | Sort-Object FullName) {
  $name = $f.BaseName.ToLower()
  if ($seen.ContainsKey($name)) { continue }
  $seen[$name] = 1
  $line = & $Decoder $f.FullName $OutDir
  if ($LASTEXITCODE -ne 0) { throw "decoding $($f.Name) failed" }
  $total += [int]($line -split ' ')[1]
}
Write-Host "$($seen.Count) movies, $total frames decoded to $OutDir"
