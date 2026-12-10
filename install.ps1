# Qwenty インストーラ (管理者として実行すること)
#   C:\Program Files\Qwenty に dist\x64, dist\x86, server を配置し、両アーキテクチャの DLL を登録する。
param([string]$InstallDir = (Join-Path $env:ProgramFiles "Qwenty"))
$ErrorActionPreference = "Stop"

$id = [Security.Principal.WindowsIdentity]::GetCurrent()
if (-not (New-Object Security.Principal.WindowsPrincipal $id).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
  Write-Error "管理者権限が必要です。管理者として PowerShell を開いて再実行してください。"
  exit 1
}

$src = $PSScriptRoot
foreach ($p in "dist\x64\Qwenty.dll", "dist\x86\Qwenty.dll", "server\qwenty-server.mjs", "server\converter.mjs", "server\zenz.mjs", "server\zenz-gguf.mjs", "server\zplan.mjs", "server\qlayer.mjs",
               "server\llama\cpu\llama-server.exe", "server\data\manifest.json", "server\vendor\engine.js",
               "server\mozc-dict\dictionary00.txt", "server\mozc-dict\dictionary09.txt", "server\mozc-dict\connection_single_column.txt", "server\mozc-dict\id.def") {
  if (-not (Test-Path (Join-Path $src $p))) { Write-Error "$p が見つかりません。先に build.cmd を実行し、server\data を用意してください。"; exit 1 }
}

# 既存の登録を外してから上書きする (DLL がロード中だと置換できないため)
$sys64 = Join-Path $env:windir "System32\regsvr32.exe"
$sys32 = Join-Path $env:windir "SysWOW64\regsvr32.exe"
if (Test-Path (Join-Path $InstallDir "x64\Qwenty.dll")) { & $sys64 /s /u (Join-Path $InstallDir "x64\Qwenty.dll") }
if (Test-Path (Join-Path $InstallDir "x86\Qwenty.dll")) { & $sys32 /s /u (Join-Path $InstallDir "x86\Qwenty.dll") }
Get-CimInstance Win32_Process -Filter "Name='node.exe'" -ErrorAction SilentlyContinue |
  Where-Object { $_.CommandLine -like "*qwenty-server.mjs*" } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
# Zenzai の llama-server (インストール先のもの、または Qwenty のキャッシュ上のモデルを使うもの) も止める
Get-CimInstance Win32_Process -Filter "Name='llama-server.exe'" -ErrorAction SilentlyContinue |
  Where-Object { ($_.ExecutablePath -like "$InstallDir\*") -or ($_.CommandLine -like "*\Qwenty\cache\zenz-*") } |
  ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }

New-Item -ItemType Directory -Force $InstallDir | Out-Null
foreach ($a in "x64", "x86") {
  $d = Join-Path $InstallDir $a
  New-Item -ItemType Directory -Force $d | Out-Null
  # 使用中の DLL は上書きできないが改名はできるので、古い DLL を退避してから置く (退避分は次回以降に掃除)
  Get-ChildItem $d -Filter "Qwenty.dll.old-*" -ErrorAction SilentlyContinue | ForEach-Object { try { Remove-Item $_.FullName -Force -ErrorAction Stop } catch {} }
  $cur = Join-Path $d "Qwenty.dll"
  if (Test-Path $cur) { Rename-Item $cur ("Qwenty.dll.old-" + (Get-Date -Format "yyyyMMddHHmmss")) }
  try { Copy-Item (Join-Path $src "dist\$a\*") $d -Force -Recurse -Exclude *.lib, *.exp }
  catch { Write-Error "DLL を配置できません。サインアウト/再起動してから再実行してください。`n$_"; exit 1 }
}
$sd = Join-Path $InstallDir "server"
New-Item -ItemType Directory -Force $sd | Out-Null
# server: スクリプト、vendor (engine)、data (Qwenese エンジンのデータ)、mozc-dict (かな漢字変換の辞書 + ライセンス)。
# server\test (開発用テスト) と data.tar.gz は配置しない。辞書のバイナリキャッシュは初回起動時に
# %LOCALAPPDATA%\Qwenty\cache へ自動生成される (数秒)。
# Zenzai: zenz.mjs / zplan.mjs / qlayer.mjs / zenz-gguf.mjs、llama (llama.cpp の llama-server ランタイム、CPU 版 / あれば cuda 版)、
# zenz (モデル GGUF。CC BY-SA 4.0)。eval\ (評価用) は配置しない。
foreach ($item in "qwenty-server.mjs", "converter.mjs", "zenz.mjs", "zenz-gguf.mjs", "zplan.mjs", "qlayer.mjs", "lexicon.json", "test-client.mjs", "vendor", "data", "mozc-dict", "llama", "zenz", "node") {
  $from = Join-Path $src "server\$item"
  if (Test-Path $from) { Copy-Item $from $sd -Recurse -Force }
}
foreach ($f in "LICENSE", "NOTICE", "README.ja.md") { if (Test-Path (Join-Path $src $f)) { Copy-Item (Join-Path $src $f) $InstallDir -Force } }

# regsvr32 は GUI プログラムなので、Start-Process -Wait で終了と終了コードを待つ
foreach ($r in @(@($sys64, "x64"), @($sys32, "x86"))) {
  $dll = Join-Path $InstallDir "$($r[1])\Qwenty.dll"
  $p = Start-Process -FilePath $r[0] -ArgumentList "/s `"$dll`"" -Wait -PassThru
  if ($p.ExitCode -ne 0) { Write-Error "$($r[1]) の登録に失敗しました (regsvr32 exit $($p.ExitCode))"; exit 1 }
}

Write-Host ""
Write-Host "Qwenty をインストールしました: $InstallDir" -ForegroundColor Green
Write-Host @"

【有効化の手順】
  1. 設定 > 時刻と言語 > 言語と地域 > 日本語 の「...」> 言語のオプション
  2. キーボード > 「キーボードを追加する」 > 「Qwenty」 を選択
  3. タスクバーの入力インジケーター (またはWin+Space) で Qwenty に切り替え
  4. 半角/全角 (または Alt+`) で 日本語入力 / 直接入力 を切り替え
  Qwenese の強さ: HKCU\Software\Qwenty の Strength (DWORD, 0-200, 既定 120)
  Zenzai (ニューラルかな漢字変換) は既定で有効。無効にするには環境変数 QWENTY_ZENZ=0 (README.ja.md の「Zenzai」参照)
"@
