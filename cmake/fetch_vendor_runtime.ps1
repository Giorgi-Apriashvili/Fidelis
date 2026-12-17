param(
  [Parameter(Mandatory = $true)]
  [string]$OutDir
)

$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSScriptRoot
$outAbs = [System.IO.Path]::GetFullPath($OutDir)
$tmpDir = Join-Path ([System.IO.Path]::GetTempPath()) ("fidelis_vendor_fetch_" + [System.Guid]::NewGuid().ToString("N"))

New-Item -ItemType Directory -Force -Path $outAbs, $tmpDir | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $outAbs 'avisynth'), (Join-Path $outAbs 'ffms2'), (Join-Path $outAbs 'ffmpeg') | Out-Null

function Get-7zExe {
  $cmd = Get-Command 7z -ErrorAction SilentlyContinue
  if ($cmd) { return $cmd.Source }
  foreach ($cand in 'C:\Program Files\7-Zip\7z.exe', 'C:\Program Files (x86)\7-Zip\7z.exe') {
    if (Test-Path $cand) { return $cand }
  }
  throw "7z.exe is required to extract AviSynth+ and FFMS2 archives"
}

try {
  $sevenZip = Get-7zExe

  # 1. AviSynth+ 3.7.3 x64 core DLL
  $avsUrl = 'https://github.com/AviSynth/AviSynthPlus/releases/download/v3.7.3/AviSynthPlus_3.7.3_20230715-filesonly.7z'
  $avsArc = Join-Path $tmpDir 'avisynth.7z'
  $avsExt = Join-Path $tmpDir 'avisynth'
  Write-Output "Fetching AviSynth+ 3.7.3 x64..."
  Invoke-WebRequest -Uri $avsUrl -OutFile $avsArc
  & $sevenZip x -y "-o$avsExt" $avsArc | Out-Null
  $avsDll = Get-ChildItem -Path $avsExt -Recurse -Filter 'AviSynth.dll' |
            Where-Object { $_.DirectoryName -match 'x64' } | Select-Object -First 1
  if (-not $avsDll) { throw "Could not locate x64 AviSynth.dll in AviSynth+ archive" }
  Copy-Item -Force $avsDll.FullName (Join-Path $outAbs 'avisynth\AviSynth.dll')

  # 2. FFMS2 5.0 x64 plugin DLL
  $ffmsUrl = 'https://github.com/FFMS/ffms2/releases/download/5.0/ffms2-5.0-msvc.7z'
  $ffmsArc = Join-Path $tmpDir 'ffms2.7z'
  $ffmsExt = Join-Path $tmpDir 'ffms2'
  Write-Output "Fetching FFMS2 5.0 x64..."
  Invoke-WebRequest -Uri $ffmsUrl -OutFile $ffmsArc
  & $sevenZip x -y "-o$ffmsExt" $ffmsArc | Out-Null
  $ffmsDll = Get-ChildItem -Path $ffmsExt -Recurse -Filter 'ffms2.dll' |
             Where-Object { $_.DirectoryName -match 'x64' } | Select-Object -First 1
  if (-not $ffmsDll) { throw "Could not locate x64 ffms2.dll in FFMS2 archive" }
  Copy-Item -Force $ffmsDll.FullName (Join-Path $outAbs 'ffms2\ffms2.dll')

  # 3. Real standalone static ffmpeg.exe + ffprobe.exe (skip tiny Chocolatey shim wrappers)
  $ffDst = Join-Path $outAbs 'ffmpeg\ffmpeg.exe'
  $fpDst = Join-Path $outAbs 'ffmpeg\ffprobe.exe'
  $foundReal = $false

  $candDirs = @(
    'C:\ProgramData\chocolatey\lib\ffmpeg\tools\ffmpeg\bin',
    'C:\ProgramData\chocolatey\lib\ffmpeg-full\tools\ffmpeg\bin'
  )
  $ffCmd = Get-Command ffmpeg -ErrorAction SilentlyContinue
  if ($ffCmd) { $candDirs = @((Split-Path -Parent $ffCmd.Source)) + $candDirs }

  foreach ($d in $candDirs) {
    $f1 = Join-Path $d 'ffmpeg.exe'
    $f2 = Join-Path $d 'ffprobe.exe'
    if ((Test-Path $f1) -and (Test-Path $f2)) {
      if (((Get-Item $f1).Length -gt 5MB) -and ((Get-Item $f2).Length -gt 5MB)) {
        Copy-Item -Force $f1 $ffDst
        Copy-Item -Force $f2 $fpDst
        $foundReal = $true
        Write-Output "Staged standalone FFmpeg/FFprobe from $d"
        break
      }
    }
  }

  if (-not $foundReal) {
    $ffZip = Join-Path $tmpDir 'ffmpeg.zip'
    $ffExt = Join-Path $tmpDir 'ffmpeg'
    $urls = @(
      'https://github.com/BtbN/FFmpeg-Builds/releases/download/latest/ffmpeg-n7.1-latest-win64-gpl-7.1.zip',
      'https://github.com/BtbN/FFmpeg-Builds/releases/download/latest/ffmpeg-master-latest-win64-gpl.zip'
    )
    $downloaded = $false
    foreach ($u in $urls) {
      try {
        Write-Output "Fetching standalone FFmpeg from $u..."
        Invoke-WebRequest -Uri $u -OutFile $ffZip
        $downloaded = $true
        break
      } catch {
        Write-Warning "Failed to download ${u}: $_"
      }
    }
    if (-not $downloaded) { throw "Failed to download standalone FFmpeg build" }
    Expand-Archive -Path $ffZip -DestinationPath $ffExt -Force
    $f1 = Get-ChildItem -Path $ffExt -Recurse -Filter 'ffmpeg.exe' | Select-Object -First 1
    $f2 = Get-ChildItem -Path $ffExt -Recurse -Filter 'ffprobe.exe' | Select-Object -First 1
    if (-not $f1 -or -not $f2) { throw "Could not find ffmpeg.exe / ffprobe.exe in downloaded archive" }
    Copy-Item -Force $f1.FullName $ffDst
    Copy-Item -Force $f2.FullName $fpDst
  }

  # Sanity checks
  if (((Get-Item $ffDst).Length -le 5MB) -or ((Get-Item $fpDst).Length -le 5MB)) {
    throw "Bundled ffmpeg.exe / ffprobe.exe appear to be shim wrappers (< 5 MB)"
  }
  & $ffDst -version | Select-Object -First 1
  & $fpDst -version | Select-Object -First 1

  Copy-Item -Force (Join-Path $repoRoot 'THIRD_PARTY_NOTICES.txt') (Join-Path $outAbs 'THIRD_PARTY_NOTICES.txt')
  Write-Output "Vendor fallback runtime staged in $outAbs"
} finally {
  Remove-Item -Recurse -Force $tmpDir -ErrorAction SilentlyContinue
}
