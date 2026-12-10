# Qwenty

**Qwenese を打てる Windows 用日本語 IME。**
ふつうに日本語を打って Enter を押すと、内容語が同じ意味の他の言語の語に置き換わります（助詞はそのまま）。

```
今日の天気は快晴です      →  todayの날씨は快晴です
川にかかっている橋を渡る  →  川にかかっている桥を渡る
法律を改正する            →  lawを改正する
日本語入力を開発中です    →  japanese inputを개발中です
```

Qwenese の置き換えには [qwenese-engine](https://github.com/GrEarl/qwenese-engine) を使い、意味が合う置き換えだけを選ぶ層（`server/qlayer.mjs` と意味の辞書 `server/lexicon.json`）を足しています。
かな漢字変換は Mozc OSS 辞書と [Zenzai](https://github.com/azooKey/AzooKeyKanaKanjiConverter/blob/main/Docs/zenzai.md)（zenz-v3.2-small、ローカルの CPU で動作）です。

PV: Releases の `Qwenty-PV.mp4`

## インストール（使うだけの人）

1. [Releases](../../releases) から `Qwenty-<版>-win.zip` を落として展開する
2. `install.cmd` をダブルクリック（管理者として実行されます）
3. 設定 > 時刻と言語 > 言語と地域 > 日本語 > 言語のオプション > キーボードを追加 > **Qwenty**
4. Win+Space で Qwenty に切り替える

消すときは `uninstall.cmd`。Node.js は zip に同梱しているので、別に入れる必要はありません。

## 開発

- 必要なもの: Visual Studio Build Tools（C++ デスクトップ）、Node.js 22 以上
- ビルド: `build.cmd`（`dist\x64`, `dist\x86` に DLL とテスト）
- テスト: `node --test server\test\`、`dist\x64\qwenty-test.exe server\qwenty-server.mjs`（どちらも何も登録しません）
- 配布 zip: `make-dist.ps1`
- 詳しい構成・設定・評価: [README.ja.md](README.ja.md)

### データ

大きいデータはリポジトリに入れていません。いちばん簡単なのは、Releases の zip の `server\` から次をこのリポジトリの `server\` にコピーすることです。

| フォルダー | 中身 | 入手元 / ライセンス |
|---|---|---|
| `server/data/` | Qwenese エンジンのデータ | [qwenese-engine](https://github.com/GrEarl/qwenese-engine) |
| `server/mozc-dict/` の辞書 | かな漢字変換の辞書 | [google/mozc](https://github.com/google/mozc) `src/data/dictionary_oss/`（BSD-3 / IPAdic） |
| `server/zenz/ggml-model-Q5_K_M.gguf` | Zenzai のモデル | [Miwa-Keita/zenz-v3.2-small-gguf](https://huggingface.co/Miwa-Keita/zenz-v3.2-small-gguf)（CC BY-SA 4.0） |
| `server/llama/cpu/` | llama.cpp の `llama-server`（CPU 版） | [ggml-org/llama.cpp](https://github.com/ggml-org/llama.cpp) Releases（MIT） |

## ライセンス

Qwenty 本体は [LICENSE](LICENSE)。同梱・利用しているもののライセンスと表記は [NOTICE](NOTICE) にあります（Zenzai のモデルは CC BY-SA 4.0）。
