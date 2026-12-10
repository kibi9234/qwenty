# Qwenty

入力した日本語を「Qwenese」風 (文中に他言語の単語が混ざる文体) に変換して確定する、Windows 用の日本語 IME (TSF テキストサービス) です。
かな漢字変換は **自前のコンバーター** (Mozc OSS 辞書 + 連接コストの Viterbi、`server\converter.mjs`) で行い、
Qwenese 化は JavaScript ライブラリ [qwenese-engine](https://github.com/GrEarl/qwenese-engine) (Apache-2.0) で行います。
どちらも Node.js の常駐サーバー (サイドカー) で動かし、IME 本体 (C++ DLL) は薄いクライアントとして名前付きパイプで呼び出します。
(従来使っていた Windows の IFELanguage は、サーバーに届かないときのフォールバックにだけ使います。)

```
キー入力 -> ローマ字→ひらがな -> 名前付きパイプ \\.\pipe\qwenty-engine (op:"convert")
         -> Node サイドカー: 辞書の格子 + Viterbi -> 文節 (今日の / 天気は / 快晴です) と文節ごとの候補
                             -> 最良パスを Qwenese 化 (qwenese-engine) -> 表示 / 確定
```

## 構成

| パス | 内容 |
|---|---|
| `server\qwenty-server.mjs` | Node サイドカー。パイプで待ち受け、`convert` / `candidates` (v2) と従来の `{text,...}` (v1) に答える |
| `server\zenz.mjs` / `zplan.mjs` / `qlayer.mjs` / `zenz-gguf.mjs` | Zenzai (llama-server の起動・トークナイザ・要求) / Mozc 格子への対応付けと採用ルール / Qwenese 層 / GGUF の pre-tokenizer 書き換え |
| `server\llama\cpu\` | llama.cpp b13132 の公式 Windows CPU 版 (llama-server.exe ほか、MIT) |
| `server\zenz\` | zenz-v3.2-small の GGUF (Q5_K_M、CC BY-SA 4.0) |
| `server\eval\` | 評価セット `cases.jsonl` と `run.mjs` (Mozc と Zenzai の比較) |
| `server\converter.mjs` | かな漢字コンバーター (辞書の二分探索、格子、Viterbi、A* の N-best、文節化)。辞書のバイナリキャッシュを作る |
| `server\mozc-dict\` | Mozc OSS 辞書 (`dictionary00-09.txt`, `connection_single_column.txt`, `id.def`) とライセンス (下記) |
| `server\vendor\` | `engine.js` (Qwenty による改変あり。冒頭に明記) と engine の `LICENSE` / `NOTICE` |
| `server\data\` | エンジンのデータ (`manifest.json` ほか、約 256 MiB)。別途配置 |
| `server\test\` | サーバーのテスト (`node --test server\test`) |
| `server\test-client.mjs` | サーバー動作確認用クライアント (v1) |
| `ime\` | TSF テキストサービス DLL (`Qwenty.dll`) のソース (C++17、ATL/MFC 不使用) |
| `tools\qwenty-test.cpp` | TSF 非依存部分のテスト exe (ローマ字表 / JSON / v2 応答の解析 / 文節の境界計算 / IFELanguage / パイプ) |
| `build.cmd` / `build.ps1` | ビルド (x64 と x86)。出力は `dist\x64`, `dist\x86` |
| `install.ps1` / `uninstall.ps1` | インストール / アンインストール (管理者) |

## 必要なもの

- Windows 10 / 11
- Node.js (PATH 上、または `C:\Program Files\nodejs\node.exe`)。Intl.Segmenter("ja") のフル ICU 入りビルド (公式版)。動作確認: Node 26.13.1
- ビルドする場合: Visual Studio Build Tools (MSVC + Windows SDK)。CMake は不要

## ビルド

```powershell
.\build.cmd          # x64 と x86 の両方
.\build.cmd x64      # 片方だけ
```

`build.ps1` が vswhere で Build Tools を検出し、`vcvars64.bat` / `vcvars32.bat` の環境で `cl` / `rc` / `link` を呼びます。
(PATH に不正な引用符があると vcvars が失敗するため、ビルド用の一時バッチでは PATH を最小化しています。)
CRT は静的リンク (`/MT`) で、他アプリに VC++ ランタイムを要求しません。

### テスト (何も登録しません)

```powershell
.\dist\x64\qwenty-test.exe .\server\qwenty-server.mjs
.\dist\x86\qwenty-test.exe .\server\qwenty-server.mjs
```

ローマ字変換 / JSON 解析 / v2 応答の解析 / 文節の境界計算のアサート、IFELanguage による `きょうはいいてんきですね` の変換、
パイプ往復 (v1 と v2 `convert`) を確認します。パイプ試験は **専用の名前のパイプ (`qwenty-test-<pid>`) と一時キャッシュ** で試験用サーバーを
起動して終了時に止めるので、インストール済みのサーバーには触れません (`--installed-pipe` を付けると既定のパイプを使います)。

サーバー (コンバーター + プロトコル) のテスト:

```powershell
node --test server\test            # converter.test.mjs / protocol.test.mjs (専用パイプでサーバーを起動)
```

サーバー単体の確認:

```powershell
node server\qwenty-server.mjs      # 別ウィンドウで常駐 (--pipe=名前 または環境変数 QWENTY_PIPE でパイプ名を変更可)
node server\test-client.mjs        # 東京の空気と今日の天気。 を変換して表示 (v1)
```

## インストール / アンインストール

管理者の PowerShell で:

```powershell
.\install.ps1       # C:\Program Files\Qwenty に配置し、x64/x86 両方を regsvr32 で登録
.\uninstall.ps1     # 登録解除、サーバー停止、フォルダ削除
```

インストール後、**設定 > 時刻と言語 > 言語と地域 > 日本語 > 言語のオプション > キーボード > キーボードを追加する > Qwenty** を追加し、
Win+Space (またはタスクバーの入力インジケーター) で Qwenty に切り替えます。

## 使い方

| 操作 | 動作 |
|---|---|
| 半角/全角 (`VK_KANJI` / `VK_OEM_AUTO` / `VK_OEM_ENLW`)、Alt+`` ` `` | 日本語入力 (開) / 直接入力 (閉) の切替。有効化時は既定で「開」 |
| アルファベット | ローマ字をひらがなに変換して下線付きで表示 (読み: 点線下線) |
| `nn` / `n'` / `xn` | 「ん」。子音の重複は「っ」(`kitte` → きって)。`x`/`l` で小書き (`xtu` → っ, `xya` → ゃ) |
| `-` `,` `.` `[` `]` `/` `?` `!` `~` | ー 、 。 「 」 ・ ？ ！ 〜 |
| 数字・その他の ASCII | 半角のまま読みに入る (変換中でなければ素通し) |
| Space / ↓ (読み・ライブ変換中) | 読みを **文節に分けて変換** した表示にする (下記)。フォーカス中の文節が太い下線、他は細い下線。F6/F7 で固定した表示で Space を押すと再変換 |
| Space / ↓ (文節表示中) | フォーカス中の文節の **候補ウィンドウ**を開く。開いている間は次の候補 |
| ← / → (文節表示中) | フォーカスする文節を移動 (候補ウィンドウが開いていれば選択を採用して閉じてから移動)。Home / End / Tab も移動 |
| Shift+← / Shift+→ (文節表示中) | フォーカス中の文節を縮める / 伸ばす (サーバーで区切りを固定して再変換。他の文節の選択は維持) |
| Enter | 全体を確定 (候補ウィンドウ表示中は選択中の候補を反映して確定)。読みのままなら読みを確定 |
| Esc | 候補ウィンドウを閉じて変換直後の表示に戻る → もう一度で読みに戻る → 読み状態ではキャンセル。Backspace でも変換後は読みに戻る |
| F6 / F7 | ひらがな / カタカナ (Qwenese なしで確定可能な状態) |
| 変換中に文字キー | 現在の表示を確定してから新しい入力を開始 |

### 文節変換

```
きょうのてんきはかいせいです  --Space-->  [今日の天気は] [改正です]      (太い下線 = フォーカス)
                                      --Shift+→/←--> 文節の長さを変えて再変換
                                      --Space/↓-->   フォーカス文節の候補: 改正です / 快晴です / 回生です / correctionです* ...
```

- 変換は Mozc OSS 辞書 (IPAdic 系) の単語コスト + 品詞の連接コストの Viterbi で行います。助詞・助動詞・接尾辞などの付属語は直前の自立語の文節に付きます (MS-IME 風)。
  辞書にある複合語は 1 語として扱われるため、`今日の天気` は 1 つの単語になることがあります (Shift+←/→ で区切りを変えられます)。
- 文節の候補: 自立語部分の同音語を連接コスト順に並べ (`かいせい` → 改正 / 快晴 / 回生 / 改姓 ...)、その後ろに付属語をそのまま付けます。
  先頭 3 件の漢字候補の次に **Qwenese 候補** (その単語の別言語の語。例: `correctionです`。一覧では `qwenese` 種別) が入り、最後にひらがな・カタカナ。最大 約 30 件 + かな。
- 候補を選ぶとその文節だけが置き換わります。数字キー 1〜9 / クリックは「その候補を文節に採用してウィンドウを閉じる」(確定は Enter)。
- 候補はサーバーが「その文節の最良の単語」について qwenese-engine に尋ねます。エンジンの語彙に無い語 (例: `快晴`) のときは、別 seed での文全体の Qwenese 化の結果から該当文節を拾って代用します。
- サーバーに届かない / 辞書の読み込み中のときは、従来どおり IFELanguage (MS-IME) の文全体変換にフォールバックします (文節移動なし、Space の 2 回目で全体の候補ウィンドウ)。

### 候補ウィンドウ

Windows 11 の標準 IME 風のポップアップです (ライト/ダークはシステムのアプリテーマに追従、角丸、選択行はアクセント色、フォントはシステムのメッセージフォント。描画は Direct2D + DirectWrite で、多言語の混在でもフォントフォールバックされます。使えない環境では GDI で描画)。
フォーカスを奪わず、合成文字列の直下 (画面下に入らなければ上) に出ます。1 ページ 9 件で、複数ページのときだけ「▲▼ n / N」を表示します。行のマウスクリックで選択して確定します。

**変換候補** (文節表示で Space / ↓): **フォーカス中の文節の候補** — 漢字 (連接コスト順) の先頭 3 件 → Qwenese 候補 (`correctionです` など) → 残りの漢字 → ひらがな → カタカナ。本文にはフォーカス文節に選択中の候補が表示されます。
(サーバー不通のフォールバック時は従来どおり、全体の Qwenese 変種 (最大 9 件、最大 12 回 / 約 300 ms) → IFELanguage の漢字かな混じり → ひらがな → カタカナ。)

| 操作 | 動作 |
|---|---|
| Space / ↓ / Tab | 次の候補 (末尾で先頭へ) |
| ↑ / Shift+Tab | 前の候補 |
| PageUp / PageDown | 前 / 次のページ |
| 1〜9 | その行を選んで文節に採用し、ウィンドウを閉じる (確定は Enter。フォールバック時は即確定) |
| ← / → | 選択を採用してウィンドウを閉じ、前 / 次の文節へ (Shift 付きは文節の伸縮) |
| Enter | 選択中の候補を反映して全体を確定 |
| Esc | ウィンドウを閉じて、その文節を開く前の表示に戻す (もう一度で読みに戻る) |

**入力予測** (読みが 2 文字以上のとき、入力のたびに表示。ヘッダ「Tab キーを押して選択します」): 漢字変換結果 + Qwenese 変種 2 件。Qwenese 側はサーバーが 150 ms 以内に答えたものだけを載せ、遅い・不通のときは省略します (入力は待たせません。失敗後 2 秒は問い合わせない)。
Tab でリストに入り (↑↓ / Tab で移動、Enter で確定、1〜9 で直接確定、Esc でリストから出る)、そのまま文字を打つと読みの入力に戻ります。
パスワード欄 (InputScope が IS_PASSWORD) では合成も予測も行いません。
アプリが候補 UI を自前で描画する場合 (`ITfCandidateListUIElement` の `bShow=FALSE`) は、独自ウィンドウを出しません。
### ライブ変換 (自動 Qwenese 化、既定で有効)

読みを入力している間、本文には読みの **Qwenese 変換結果が自動で表示** されます (サーバーの Viterbi 最良パス → Qwenese。細い実線下線)。末尾の未確定ローマ字 (`k` など) は打ったまま表示されます。
読み (かな) が変わったときだけ再変換し、Qwenese の seed は 1 回の入力 (合成) の間は固定なので、キーごとにランダムにちらつきません。
サーバーへの呼び出しは短いタイムアウト (120 ms、キー 1 回あたり合計約 200 ms 以内)。Qwenese が付かなければ漢字の最良パス、サーバーが遅い・不通・辞書読み込み中のときは IFELanguage の変換 → Qwenese、それも使えなければかなを表示します (入力は待たせません)。サーバーは入力開始時に必要なら非同期で起動します。

- Space / ↓: 表示中の文を **文節表示** にします (表示は変わらず、下線だけ文節ごとに変わる)。そこから ←/→、Shift+←/→、Space/↓ (候補ウィンドウ) が使えます
- Enter: 表示中の変換結果を確定
- Esc: 本文を素のかな読みに戻す (もう一度でキャンセル)。次に文字を打つかBackspace で再びライブ変換
- Backspace: 読みを編集して再変換
- F6 / F7: ひらがな / カタカナ
- 入力予測ウィンドウ (読み 2 文字以上): Qwenese 変種 (表示中のものが先頭、別 seed のもの最大 2 件。ライブ呼び出しが 100 ms を超えたときは省略) → 漢字 (Viterbi の最良パス) → かな。Tab で入る操作は従来どおり

`HKCU\Software\Qwenty` の `LiveConversion` (DWORD, 既定 1) を 0 にすると、読みは素のかな表示のままで、1 回目の Space で変換 (文節表示、Qwenese 化済み) します。
### 設定

`HKCU\Software\Qwenty` の `Strength` (DWORD, 0〜200, 既定 120) で Qwenese の強さを変更します。変換のたびに読み直されます。

Prediction (DWORD, 既定 1) を 0 にすると入力予測ウィンドウを出しません。LiveConversion は下記。どちらも入力開始ごとに読み直されます。

```powershell
New-Item HKCU:\Software\Qwenty -Force | Out-Null
Set-ItemProperty HKCU:\Software\Qwenty -Name Strength -Type DWord -Value 120
```

### サーバー

DLL は初回変換時にパイプ `\\.\pipe\qwenty-engine` へ接続し、無ければ `node.exe "<インストール先>\server\qwenty-server.mjs"` を (プロセスごとに 1 回) 起動します。
接続・起動待ちは合計 約 1.5 秒まで、応答待ちは最大 5 秒。サーバーに届かない場合は **Qwenese 化せず漢字かな混じりの通常変換結果** をそのまま表示します (失敗後 5 秒間は再試行せず、キー入力を待たせません)。
サーバーは 30 分間リクエストが無いと終了し、次の変換で自動再起動します。ログは `%LOCALAPPDATA%\Qwenty\server.log` (64 KiB で回転)。

**辞書キャッシュ**: 初回起動時に `server\mozc-dict\*.txt` (約 97 MB のテキスト) を、ワーカースレッドで `%LOCALAPPDATA%\Qwenty\cache\mozc-dict.bin` (約 54 MB) にコンパイルします
(この PC で約 1 秒。サーバーのイベントループはブロックしません)。2 回目以降はこのファイルを読むだけ (数十 ms) です。辞書の読み込み中に `convert` を受けると
`{"ok":false,"error":"loading"}` を返し、DLL は IFELanguage のフォールバックを使います (v1 の `{text,...}` は辞書に関係なく動きます)。
アンインストールしてもキャッシュは残るので、不要なら `%LOCALAPPDATA%\Qwenty` を削除してください。
サーバーのメモリは、辞書 + 連接表で約 60 MB、Qwenese エンジンを含めて約 260 MB (Working Set、この PC での実測)。

**プロトコル v2** (改行区切り JSON。`boundaries` は読みの内側の区切り位置 = UTF-16 単位のオフセット):

```
{"op":"convert","reading":"かいせいです","strength":120,"seed":1,"boundaries":[4],"qcand":true}
 -> {"ok":true,"cuts":[4],"segments":[{"reading":"かいせい","start":0,"end":4,"candidates":[{"text":"改正","kind":"kanji"},...,{"text":"correction","kind":"qwenese"},...]},...],
     "best":"改正です","bestSegments":[...],"qwenese":"correctionです","qweneseSegments":[...]}
{"op":"candidates","reading":"...","boundaries":[...],"index":1}   -> {"ok":true,"index":1,"candidates":[...]}   (Qwenese 込みの完全な候補)
{"op":"ping"}                                                      -> {"ok":true,"dict":"ready|loading|error","engine":"ready|loading|error"}
```

追加の要求項目 (任意): `"context"` (カーソル直前の文字列。最大 20 文字を使用)、`"zenzWaitMs"` (Zenzai を待つ最大 ms。既定 60)、`"zenz":false` (Zenzai を使わない)。
応答の `"zenz"`: `aligned` / `same` / `approx` (Zenzai の結果を採用) / `mozc` / `rejected:<理由>` / `off` (Mozc のみ) / `pending` (間に合わず Mozc、計算は継続中)。
`ping` は `"zenz":"ready|starting|failed|off|disabled"` も返します。

`kind` は `kanji` / `qwenese` / `hiragana` / `katakana`。`convert` は 10 ms を超えると残りの文節の Qwenese 候補を省略し (`"partial":true`)、`candidates` で取得できます。

## Zenzai (ニューラルかな漢字変換)

Mozc 辞書の Viterbi だけでは文脈が分からず `かいせい` が 改正 になる、といった誤りが出るため、[Zenzai](https://github.com/azooKey/AzooKeyKanaKanjiConverter/blob/main/Docs/zenzai.md)
の言語モデル **zenz** ([Miwa-Keita/zenz-v3.2-small-gguf](https://huggingface.co/Miwa-Keita/zenz-v3.2-small-gguf)、`ggml-model-Q5_K_M.gguf`、約 70 MiB) で
「ひらがな → 漢字かな混じり文」を生成し、これを最良結果にします。Qwenese 化はその**漢字結果の上**に行うので、最初の表示から「正しい漢字 + Qwenese」になります。

```
読み (+ カーソル直前の最大 20 文字 = 左文脈)
  -> Node サーバー: llama-server (llama.cpp, 127.0.0.1, 非表示, 起動時に空きポートを自動選択) の /completion (貪欲デコード)
     プロンプト (zenz v3): U+EE02 <左文脈> U+EE00 <読みのカタカナ> U+EE01  ->  漢字文 </s>
  -> 文節への対応付け: Mozc 辞書の格子 (+ かなそのままのノード) で「表層の連結 = zenz の出力、読みの連結 = 入力」になる経路を探し、
     その経路から文節を作る。各文節の候補は zenz の表層が先頭、後ろに Mozc の候補 (同音語・かな・カタカナ)。
     経路が無いときは Mozc の文節に zenz の文字列を文字単位で割り当てる (読みが 4 文字以上で、Mozc 結果と 6 割以上一致するときだけ)。
  -> Qwenese 化 (下記)
```

- **応答時間 (ライブ変換でキー入力を待たせない)**: サーバーは Zenzai の答えを既定 60 ms (要求の `zenzWaitMs` で変更、読みの確定時は 300〜500 ms) だけ待ち、間に合わなければ
  Mozc の結果を返します (応答の `"zenz":"pending"`)。llama-server への要求は継続し、結果はキャッシュ (文脈 + 読み) に入ります。確定 (Enter) / 変換 (Space) の前に
  結果が `pending` のままなら DLL が待ち時間を延ばして再要求します。この PC (CPU、4 スレッド) では zenz の応答は中央値 約 13 ms、95% 点 約 26 ms なので、通常は間に合います。
- **フォールバック**: モデル / llama-server が無い・起動に失敗・途中で死んだ場合は、すべて従来の Mozc 辞書のみの変換になります (死んだ llama-server は 2 秒ごとの監視で
  指数バックオフ付きで再起動)。Zenzai の出力は読みと照合され、数字・英字が変わっている、同じ文字の暴走 (`ファイト!!!!`)、読みのまま返した短い入力 (辞書に変換がある場合) は採用しません。
- **左文脈**: DLL は合成の開始時に、カーソル直前の最大 20 文字を読み取り専用の編集セッションで取得し (パスワード欄では合成自体を始めない。取得できないアプリでは空)、
  `context` としてローカルのパイプにだけ送ります (外部には送信しません)。例: 「川にかかっている」+ `はしです` → 橋です、「ごはんを食べるときに使う」+ `はしです` → 箸です。
- **Qwenese 層** (`server\qlayer.mjs`): 単語 (格子の語) ごとにエンジンへ渡し、助詞・助動詞などの付属語とかなだけの語は**渡さない** (崩れない)。送り仮名は保たれていなければ却下。
  Shift_JIS にある漢字だけの置換を優先し (文字化け/豆腐の回避)、それで 1 語も置換できなければ別 seed・強度を上げて再試行 → 単語候補 → 最後に JIS 外の漢字も許可して「1 語以上置換」を保証します (`applyQwenese(..., {strictJis:true})` で JIS 外を禁止できる)。エンジンに語が無い (外来語のカタカナ、数字+助数詞、固有名詞など) 入力は置換されないことがあります。

### 設定 (環境変数、サーバー起動時に読む)

| 変数 | 既定 | 内容 |
|---|---|---|
| `QWENTY_ZENZ` | 有効 | `0` で Zenzai を使わない (llama-server も起動しない。`--zenz=0` でも可) |
| `QWENTY_ZENZ_VARIANT` | `auto` | `server\llama\<名前>\llama-server.exe` を選ぶ。`auto` は `cuda` があれば cuda、なければ `cpu` |
| `QWENTY_ZENZ_THREADS` | CPU 論理コア数 / 2 (2〜6) | llama-server のスレッド数 (CPU 版) |
| `QWENTY_ZENZ_MODEL` | `server\zenz\*.gguf` | モデルの GGUF のパス |

ping の応答 `{"zenz":"ready|starting|failed|off|disabled","zenzVariant":"cpu"}` で状態を確認できます。
**CUDA 版は同梱していません**: CPU 版で十分速い (上記) ためです。使う場合は llama.cpp の `llama-*-bin-win-cuda-*-x64.zip` と対応する `cudart-*.zip` を `server\llama\cuda\` に展開してください (`-ngl 99` で起動します)。

### モデルの扱い (重要)

zenz の GGUF は pre-tokenizer 名として `gpt2-small-japanese-char` を宣言していますが、公式の llama.cpp はこれを知らず読み込めません (azooKey 用に改造された llama.cpp が必要)。
そこで Qwenty は (1) 起動時に、GGUF のメタデータ `tokenizer.ggml.pre` だけを `default` に書き換えたコピーを `%LOCALAPPDATA%\Qwenty\cache\zenz-*.gguf` に作り (重みは無改変。`server\zenz-gguf.mjs`)、
(2) トークン化は Qwenty 自身が GGUF の語彙・マージ表で行って (バイトレベル BPE を 1 文字ずつ。ここまでの動作はテストで検証)、トークン ID を `/completion` に送り、返ってきた ID を自前で文字列に戻します。
BOS は付けません (zenz v3 の GGUF では付けないほうが正しい出力でした。付けると壊れた出力になることを確認済み)。

### 評価 (`server\eval\run.mjs`)

```powershell
node server\eval\run.mjs --variant=cpu --threads=4 --verbose --out=server\eval\results-cpu.json
```

`server\eval\cases.jsonl` (246 件: everyday / homophone / katakana / longvowel / smallkana / number / fullwidth / alnum / symbol / name / verb / keigo / casual / long / short / context。`context` を持つ 16 件は左文脈つき) で
Mozc のみと Zenzai を比較します。開発に使った PC (CPU 4 スレッド、CPU 版 llama.cpp b13132、Q5_K_M) での結果:

| | 文の完全一致 | 文字正解率 |
|---|---|---|
| Mozc のみ | 83.7% (206/246) | 95.2% |
| Zenzai | **95.5%** (235/246) | **98.3%** |

同音語 64.3% → 95.2%、文脈つき 43.8% → 93.8%、記号 80% → 100%。残りの誤りは 観/見・聴/聞・牡蠣/柿 のような文脈なしでは決まらない揺れが中心です
(`cases.jsonl` の期待値は 1 つに決めた主観的なもの。採用ルールの一部は同じ集合を見て調整したため、実際の入力ではやや低くなります)。
Qwenese: 内容語のある入力のうち 1 語以上置換できたもの 87.3% (従来の文全体 `translate` は 90.5% だが助詞・かなを崩す)、付属語・かなだけの語が崩れた出力 0% (従来方式 34.1%)、JIS 外の漢字を含む出力 6.5% (従来方式 28.5%)。
遅延 (zenz 要求のみ、キャッシュなし): 中央値 13 ms / 95% 点 26 ms。サーバーの `convert` 往復 (パイプ込み、60 ms の待ち予算、初見の読み): 中央値 16 ms / 95% 点 45 ms、キャッシュ済み 0.4 ms。

## 制限・注意

- **サンドボックス / AppContainer のアプリ** (一部のストアアプリ、ブラウザのレンダラ等) からは名前付きパイプに到達できないことがあり、その場合は通常の漢字変換になります。
- Zenzai が使えないとき (`QWENTY_ZENZ=0`、モデル・llama-server が無い、応答が間に合わない) は Mozc OSS 辞書 (IPAdic 系) のみの変換になり、文脈を考慮しないため `きょうのてんきはかいせいです` の `かいせい` は 改正 が先頭になります (快晴 は 2 番目。Space → ↓ または Shift+←/→ で選べます)。Zenzai の誤りも同様に候補から選び直せます。
- 学習 (確定した候補の優先) は未実装です。
- Qwenese の結果は seed に依存するランダム要素があり、強さが低いと候補が少なくなります。文節表示・候補ウィンドウ・予測は実機の TSF では未検証です (README 末尾の注意参照)。
- 現状は QWERTY ローマ字入力のみ (かな入力・日本語キー固有キーの細かな挙動は未対応)。読み / ライブ変換中のカーソル移動キーは無視します (文節表示中は ←/→ で文節移動)。
- 初回変換時はサーバー起動 + エンジンのロード (数百 ms〜数秒) で一瞬待たされることがあります。
- IFELanguage (`MSIME.Japan`) が無効な環境では読み (ひらがな) のまま Qwenese 変換します。
- 管理者権限で動くアプリ・ログオン画面・UAC 画面などの動作は未検証。
- DLL は全アプリにロードされます。使用中は DLL を上書き/削除できないため、更新時はサインアウトまたは再起動が必要な場合があります。
- この実装は実機の TSF 経由では未検証の部分があります (テスト exe が検証するのはローマ字・IFE・パイプのみ)。まず x64 のメモ帳などで試してください。

## ライセンス

- **zenz** (`server\zenz\ggml-model-Q5_K_M.gguf`): Miwa-Keita 作 [zenz-v3.2-small-gguf](https://huggingface.co/Miwa-Keita/zenz-v3.2-small-gguf)、**CC BY-SA 4.0**
  (<https://creativecommons.org/licenses/by-sa/4.0/>)。Zenzai は azooKey の技術です。Qwenty は重みを改変せず、メタデータ `tokenizer.ggml.pre` だけを書き換えたコピー (`%LOCALAPPDATA%\Qwenty\cache\zenz-*.gguf`) を実行時に作ります (改変の表示)。
  このコピーを再配布する場合も CC BY-SA 4.0 で、帰属表示 (作者 Miwa-Keita、元の URL、ライセンス、改変の旨) が必要です。元ファイルの SHA-256: `29c223d4c23327b80fd13ebb5ab2555057a46317997d5da391584ffbef0db673`。
- **llama.cpp** (`server\llama\cpu\`、<https://github.com/ggml-org/llama.cpp> のリリース b13132、`llama-b13132-bin-win-cpu-x64.zip`): MIT License (Copyright (c) 2023-2026 The ggml authors)。同梱の libomp は LLVM OpenMP (`LICENSE-LLVM-OpenMP`)。
- qwenese-engine (`server\vendor\engine.js`) と、そのデータ (`server\data\`) は Apache License 2.0 です。`LICENSE` と `NOTICE` を同梱しています (engine は Qwen4 トークナイザの正規表現を改変して利用しており、NOTICE にその旨が記載されています)。再配布時は両ファイルを残してください。
  `server\vendor\engine.js` は Qwenty が改変しています (単語単位の `candidates()` の公開と、スクリプトプロファイルのメモ化。冒頭に "Modified by Qwenty" の注記あり。データ `server\data\` は無改変)。
- **Mozc OSS 辞書** (`server\mozc-dict\`、<https://github.com/google/mozc> の `src/data/dictionary_oss/` と最上位の `LICENSE`、無改変):
  - Mozc 本体のライセンスは **BSD 3-Clause** (Copyright 2010-2018 Google Inc.)。`server\mozc-dict\LICENSE-mozc.txt`。
  - `dictionary_oss` の辞書は基本的に **IPAdic (mecab-ipadic-2.7.0-20070801)** で、ライセンスは NAIST の著作権表示 + ICOT Free Software の条件 (「原形・改変形を問わず、上記の著作権表示と免責条項を付けて再配布すること」、無保証)。
    Mozc の `LICENSE` に `Files: src/data/dictionary*` として全文が記載されており、`server\mozc-dict\LICENSE-mozc.txt` と `README.txt` に同梱しています。
  - 沖縄辞書 (固有名詞の補強) は Public Domain Data (制限なし)。Mozc 側が追加した語 (カタカナ語・複合語) は Mozc の BSD-3 に従います。
  - 辞書から生成するバイナリキャッシュ (`%LOCALAPPDATA%\Qwenty\cache\mozc-dict.bin`) は派生物なので、上記の表示が必要です。再配布するときは `NOTICE` と `server\mozc-dict\` のライセンスファイルを残してください。
  - `dictionary_oss` のフォルダ自体に独立した LICENSE ファイルはありません (README.txt / README.md のみ)。
- Qwenty 本体のソース (`ime\`, `tools\`, `server\qwenty-server.mjs`, `server\converter.mjs` ほか) も Apache License 2.0 として扱います。
