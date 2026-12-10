// 意味判定用の単語と置き換え候補を書き出す。
//   Mozc 辞書の名詞 (一般 / サ変接続 / 形容動詞語幹) をコストの低い (よく使う) 順に選び、
//   eval の内容語も足して、各語の置き換え候補 (qlayer の関門を通ったもの、やや緩めの閾値) を出す。
//   出力: server\eval\lexicon\batch-NN.jsonl  1 行 = {"w": 語, "c": [候補...]}
// 使い方: node server\eval\lexicon-extract.mjs [語数=3000] [1 バッチの語数=250]
import {readFileSync, writeFileSync, mkdirSync, readdirSync} from "node:fs";
import {fileURLToPath, pathToFileURL} from "node:url";
import path from "node:path";
import {wordOptions, PARAMS, setLexicon} from "../qlayer.mjs";
setLexicon(new Map()); // 判定前の素の候補を出す (意味の辞書を使わない)

const here = path.dirname(fileURLToPath(import.meta.url));
const server = path.join(here, "..");
const want = Number(process.argv[2] || 3000), per = Number(process.argv[3] || 250);

const {load} = await import(pathToFileURL(path.join(server, "vendor", "engine.js")).href);
const dataDir = path.join(server, "data");
const editor = await load({async read(f) { const b = readFileSync(path.join(dataDir, f)); return b.buffer.slice(b.byteOffset, b.byteOffset + b.byteLength); }});

// 品詞 ID -> 使う名詞か
const keepPos = new Set();
for (const line of readFileSync(path.join(server, "mozc-dict", "id.def"), "utf8").split(/\r?\n/)) {
  const m = /^(\d+) (.*)$/.exec(line);
  if (m && /^名詞,(一般|サ変接続|形容動詞語幹),/.test(m[2])) keepPos.add(Number(m[1]));
}
const best = new Map();
for (const f of readdirSync(path.join(server, "mozc-dict")).filter(f => /^dictionary\d\d\.txt$/.test(f))) {
  for (const line of readFileSync(path.join(server, "mozc-dict", f), "utf8").split(/\r?\n/)) {
    const [, lid, , cost, surface] = line.split("\t");
    if (!surface || !keepPos.has(Number(lid))) continue;
    if (!/^[\p{Script=Han}ァ-ヿ]{1,6}$/u.test(surface) || /^[ー]/u.test(surface)) continue;
    const c = Number(cost);
    if (!best.has(surface) || c < best.get(surface)) best.set(surface, c);
  }
}
const words = [...best.entries()].sort((a, b) => a[1] - b[1]).map(e => e[0]);

// eval の単語 (qwords.txt) も先頭に足す
const extra = [];
try { for (const l of readFileSync(path.join(here, "qwords.txt"), "utf8").split(/\r?\n/)) { const w = l.split(/[\t#]/)[0].trim(); if (w) extra.push(w); } } catch {}
const ordered = [...new Set([...extra, ...words])];

const loose = {...PARAMS, minScore: 0.33, minScoreSingle: 0.36, minScoreKata: 0.33, minScoreVariant: 0.4};
const rows = [];
for (const w of ordered) {
  if (rows.length >= want) break;
  let opts = [];
  try { opts = wordOptions(editor, w, w, {params: loose}); } catch {}
  const c = [...new Set(opts.map(o => o.text))].slice(0, 8);
  if (c.length) rows.push({w, c});
}
const outDir = path.join(here, "lexicon");
mkdirSync(outDir, {recursive: true});
let n = 0;
for (let i = 0; i < rows.length; i += per) {
  const name = `batch-${String(++n).padStart(2, "0")}.jsonl`;
  writeFileSync(path.join(outDir, name), rows.slice(i, i + per).map(r => JSON.stringify(r)).join("\n") + "\n", "utf8");
}
console.log(`words with candidates: ${rows.length}, candidates: ${rows.reduce((s, r) => s + r.c.length, 0)}, batches: ${n}`);
