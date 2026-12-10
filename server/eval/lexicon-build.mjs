// 意味判定 (server\eval\lexicon\labels-*.jsonl) をまとめて server\lexicon.json を作る。
//   labels の各行: {"w": 語, "good": [意味が合う置き換え...]}。good は元の候補 (batch-*.jsonl の c) に含まれるものだけ採用する。
//   手で確かめた qmeaning-labels.json と食い違う所は、手のラベルを優先しない (ここでは集計のみ表示)。
// 使い方: node server\eval\lexicon-build.mjs
import {readFileSync, writeFileSync, readdirSync, existsSync} from "node:fs";
import {fileURLToPath} from "node:url";
import path from "node:path";

const here = path.dirname(fileURLToPath(import.meta.url));
const dir = path.join(here, "lexicon");
const lex = {};
let words = 0, withGood = 0, cands = 0, kept = 0, dropped = 0, missing = 0;
for (const f of readdirSync(dir).filter(f => /^batch-\d+\.jsonl$/.test(f)).sort()) {
  const n = /batch-(\d+)/.exec(f)[1];
  const lf = path.join(dir, `labels-${n}.jsonl`);
  if (!existsSync(lf)) { console.log(`missing ${path.basename(lf)}`); missing++; continue; }
  const batch = new Map(readFileSync(path.join(dir, f), "utf8").split(/\r?\n/).filter(Boolean).map(l => { const r = JSON.parse(l); return [r.w, r.c]; }));
  for (const line of readFileSync(lf, "utf8").replace(/^﻿/, "").split(/\r?\n/)) {
    if (!line.trim()) continue;
    let r;
    try { r = JSON.parse(line); } catch { dropped++; continue; }
    const c = batch.get(r.w);
    if (!c || !Array.isArray(r.good)) { dropped++; continue; }
    const good = [...new Set(r.good.filter(g => c.includes(g)))];
    words++; cands += c.length; kept += good.length;
    if (good.length) withGood++;
    lex[r.w] = good;
  }
}
// 手で直した判定 (Haiku の判定の誤り): 語 -> 取り除く置き換え ("*" ならすべて)
const OVERRIDE = {"高度": ["*"], "言葉": ["言语", "언어"]};
for (const [w, bad] of Object.entries(OVERRIDE)) if (lex[w]) lex[w] = bad.includes("*") ? [] : lex[w].filter(g => !bad.includes(g));
writeFileSync(path.join(here, "..", "lexicon.json"), JSON.stringify(lex), "utf8");
console.log(`lexicon: ${words} words (${withGood} with a good replacement), candidates kept ${kept}/${cands}, bad lines ${dropped}, missing label files ${missing}`);
