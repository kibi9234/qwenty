# 配布用 zip を作る: release\Qwenty-<版>\ に必要なものだけを集めて release\Qwenty-<版>-win.zip にする。
#   node.exe はこの PC の Node.js を同梱する (MIT。ライセンスも同梱)。
param([string]$Version = "0.1.0")
$ErrorActionPreference = "Stop"
$root = $PSScriptRoot
$out = Join-Path $root "release\Qwenty-$Version"
if (Test-Path $out) { Remove-Item $out -Recurse -Force }
New-Item -ItemType Directory -Force $out | Out-Null

foreach ($a in "x64", "x86") {
  New-Item -ItemType Directory -Force "$out\dist\$a" | Out-Null
  Copy-Item "$root\dist\$a\Qwenty.dll" "$out\dist\$a\"
}
$sv = "$out\server"
New-Item -ItemType Directory -Force $sv | Out-Null
foreach ($item in "qwenty-server.mjs", "converter.mjs", "zenz.mjs", "zenz-gguf.mjs", "zplan.mjs", "qlayer.mjs", "lexicon.json", "vendor", "data", "mozc-dict", "llama", "zenz") {
  if (Test-Path "$root\server\$item") { Copy-Item "$root\server\$item" $sv -Recurse -Force }
}
Get-ChildItem $sv -Recurse -Include *.tar.gz, *.log | Remove-Item -Force

# Node.js を同梱
$node = (Get-Command node.exe).Source
New-Item -ItemType Directory -Force "$sv\node" | Out-Null
Copy-Item $node "$sv\node\node.exe"
$nodeLic = Join-Path (Split-Path $node) "LICENSE"
if (Test-Path $nodeLic) { Copy-Item $nodeLic "$sv\node\LICENSE-node.txt" }

foreach ($f in "install.ps1", "uninstall.ps1", "LICENSE", "NOTICE", "README.ja.md") { Copy-Item "$root\$f" $out }
# ダブルクリックで管理者として install.ps1 / uninstall.ps1 を実行する
foreach ($p in @(@("install.cmd", "install.ps1"), @("uninstall.cmd", "uninstall.ps1"))) {
  $tpl = @'
@echo off
powershell -NoProfile -Command "Start-Process powershell -Verb RunAs -ArgumentList '-NoProfile','-ExecutionPolicy','Bypass','-NoExit','-File','""%~dp0SCRIPT""'"
'@
  $cmd = $tpl.Replace("SCRIPT", $p[1]).Replace("`n", "`r`n")
  [IO.File]::WriteAllText("$out\$($p[0])", $cmd, [Text.Encoding]::GetEncoding(932))
}

# zip は 1980 年より前の日時を持てない (npm 由来などの日時 0 のファイル): 集めたファイルの日時を今にそろえる
$now = Get-Date
Get-ChildItem $out -Recurse -File | ForEach-Object { $_.LastWriteTime = $now }
$zip = Join-Path $root "release\Qwenty-$Version-win.zip"
if (Test-Path $zip) { Remove-Item $zip -Force }
Compress-Archive -Path $out -DestinationPath $zip -CompressionLevel Optimal
"{0}  {1:N1} MB" -f $zip, ((Get-Item $zip).Length / 1MB)
