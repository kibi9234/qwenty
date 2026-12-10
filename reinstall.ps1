# Qwenty を入れ直す (アンインストール -> インストール)。管理者として実行すること。
& (Join-Path $PSScriptRoot "uninstall.ps1")
& (Join-Path $PSScriptRoot "install.ps1")
Start-Sleep 3
