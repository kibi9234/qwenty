# Qwenty ビルド: VS Build Tools の vcvars を検出して cl / rc / link を実行する
# 使い方: .\build.ps1 [x64|x86|all]
param([string]$Arch = "all")
$ErrorActionPreference = "Stop"
$root = $PSScriptRoot
$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) { Write-Error "vswhere.exe not found. Install Visual Studio Build Tools (C++)."; exit 1 }
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { Write-Error "VC tools not found."; exit 1 }

function Build-One([string]$a) {
  $vcv = if ($a -eq "x86") { "vcvars32.bat" } else { "vcvars64.bat" }
  $out = Join-Path $root "dist\$a"; $obj = Join-Path $root "build\$a"
  New-Item -ItemType Directory -Force $out, $obj | Out-Null
  $shared = "`"$root\ime\romaji.cpp`" `"$root\ime\ife.cpp`" `"$root\ime\pipeclient.cpp`" `"$root\ime\candidates.cpp`" `"$root\ime\json.cpp`""
  $cf = "/nologo /utf-8 /std:c++17 /O2 /W3 /MT /EHsc /GS /DNOMINMAX /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN /Fo`"$obj\\`""
  $bat = @"
@echo off
rem PATH に不正な引用符が混ざっている環境でも vcvars が動くよう、最小の PATH にする
set "PATH=$env:SystemRoot\system32;$env:SystemRoot;$env:SystemRoot\System32\Wbem;${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer"
call "$vs\VC\Auxiliary\Build\$vcv" >nul
if errorlevel 1 exit /b 1
rc /nologo /fo "$obj\qwenty.res" "$root\ime\qwenty.rc"
if errorlevel 1 exit /b 1
cl $cf /LD $shared "$root\ime\textservice.cpp" "$root\ime\candwin.cpp" "$obj\qwenty.res" /Fe"$out\Qwenty.dll" /Fd"$obj\qwenty.pdb" /link /DEF:"$root\ime\qwenty.def" /DYNAMICBASE /NXCOMPAT /OPT:REF /OPT:ICF ole32.lib oleaut32.lib uuid.lib advapi32.lib shlwapi.lib user32.lib gdi32.lib
if errorlevel 1 exit /b 1
cl $cf $shared "$root\tools\qwenty-test.cpp" /Fe"$out\qwenty-test.exe" /Fd"$obj\test.pdb" /link ole32.lib oleaut32.lib uuid.lib advapi32.lib user32.lib
if errorlevel 1 exit /b 1
"@
  $tmp = Join-Path $obj "build-$a.cmd"
  Set-Content $tmp $bat -Encoding ascii
  Write-Host "=== building $a ==="
  & cmd.exe /c "`"$tmp`""
  if ($LASTEXITCODE -ne 0) { Write-Error "build failed ($a)"; exit 1 }
  Write-Host "=== $a OK: $out ==="
}
if ($Arch -eq "all") { Build-One "x64"; Build-One "x86" } else { Build-One $Arch }


