# Qwenty アンインストーラ (管理者として実行すること)
param([string]$InstallDir = (Join-Path $env:ProgramFiles "Qwenty"))
$ErrorActionPreference = "Continue"

$id = [Security.Principal.WindowsIdentity]::GetCurrent()
if (-not (New-Object Security.Principal.WindowsPrincipal $id).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
  Write-Error "管理者権限が必要です。管理者として PowerShell を開いて再実行してください。"
  exit 1
}

$sys64 = Join-Path $env:windir "System32\regsvr32.exe"
$sys32 = Join-Path $env:windir "SysWOW64\regsvr32.exe"
if (Test-Path (Join-Path $InstallDir "x64\Qwenty.dll")) { & $sys64 /s /u (Join-Path $InstallDir "x64\Qwenty.dll") }
if (Test-Path (Join-Path $InstallDir "x86\Qwenty.dll")) { & $sys32 /s /u (Join-Path $InstallDir "x86\Qwenty.dll") }

Get-CimInstance Win32_Process -Filter "Name='node.exe'" -ErrorAction SilentlyContinue |
  Where-Object { $_.CommandLine -like "*qwenty-server.mjs*" } |
  ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }

# Zenzai の llama-server (インストール先のもの、または Qwenty のキャッシュ上のモデルを使うもの)
Get-CimInstance Win32_Process -Filter "Name='llama-server.exe'" -ErrorAction SilentlyContinue |
  Where-Object { ($_.ExecutablePath -like "$InstallDir\*") -or ($_.CommandLine -like "*\Qwenty\cache\zenz-*") } |
  ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }

if (Test-Path $InstallDir) {
  Remove-Item $InstallDir -Recurse -Force -ErrorAction SilentlyContinue
  if (Test-Path $InstallDir) {
    Write-Warning "一部のファイルを削除できませんでした (DLL が他のアプリにロードされている可能性があります)。サインアウト/再起動後に $InstallDir を手動で削除してください。"
  }
}
Write-Host "Qwenty をアンインストールしました。" -ForegroundColor Green
