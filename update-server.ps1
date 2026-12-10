# サーバー側 (server\*.mjs) だけを C:\Program Files\Qwenty に反映して、サーバーを再起動する (管理者で実行)
# DLL の入れ替えや regsvr32 は行わない。サーバーは次に IME が使われたときに自動で起動する。
param([string]$InstallDir = (Join-Path $env:ProgramFiles "Qwenty"))
$ErrorActionPreference = "Stop"
$src = Join-Path $PSScriptRoot "server"
$dst = Join-Path $InstallDir "server"
if (-not (Test-Path $dst)) { Write-Error "$dst がありません。先に install.ps1 を実行してください。"; exit 1 }
Get-ChildItem $src -Filter *.mjs | ForEach-Object { Copy-Item $_.FullName $dst -Force }
Copy-Item (Join-Path $src "vendor") $dst -Recurse -Force
if (Test-Path (Join-Path $src "lexicon.json")) { Copy-Item (Join-Path $src "lexicon.json") $dst -Force }
Get-CimInstance Win32_Process -Filter "Name='node.exe'" |
  Where-Object { $_.CommandLine -like "*$InstallDir\server\qwenty-server.mjs*" } |
  ForEach-Object { Stop-Process -Id $_.ProcessId -Force }
Get-CimInstance Win32_Process -Filter "Name='llama-server.exe'" |
  Where-Object { ($_.ExecutablePath -like "$InstallDir\*") -or ($_.CommandLine -like "*\Qwenty\cache\zenz-*") } |
  ForEach-Object { Stop-Process -Id $_.ProcessId -Force }
Write-Host "server を更新しました: $dst" -ForegroundColor Green
