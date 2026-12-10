// node server/eval/run.mjs [--variant=cpu|cuda] [--threads=N] [--limit=N] [--strength=120] [--out=file.json] [--verbose]
// Compares Mozc-only against Zenzai(+context) on cases.jsonl: top-1 sentence accuracy, character accuracy, per category;
// Qwenese metrics (replacement rate, mangled function words, non-JIS Han) and latency. Runs in-process (no pipe).
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import {readFile} from "node:fs/promises";
import {fileURLToPath} from "node:url";
import {ensureCache, loadDict, Converter} from "../converter.mjs";
import {Zenz} from "../zenz.mjs";
import {applyQwenese, nonJisHan} from "../qlayer.mjs";
import {applyZenz} from "../zplan.mjs";

const here = path.dirname(fileURLToPath(import.meta.url)), server = path.join(here, "..");
const arg = (k, d) => { const a = process.argv.find(x => x.startsWith("--" + k + "=")); return a ? a.slice(k.length + 3) : d; };
const variant = arg("variant", "cpu"), threads = +arg("threads", 4), limit = +arg("limit", 1e9), strength = +arg("strength", 120);
const outFile = arg("out", ""), verbose = process.argv.includes("--verbose");

const cacheDir = process.env.QWENTY_CACHE || path.join(os.tmpdir(), "qwenty-eval-cache");
await ensureCache(path.join(server, "mozc-dict"), path.join(cacheDir, "mozc-dict.bin"));
const conv = new Converter(await loadDict(path.join(cacheDir, "mozc-dict.bin")));
const {load} = await import("../vendor/engine.js");
const data = new URL("../data/", import.meta.url);
const editor = await load({async read(f) { const b = await readFile(new URL(f, data)); return b.buffer.slice(b.byteOffset, b.byteOffset + b.byteLength); }});
const zenz = new Zenz({dir: server, cacheDir, variant, threads, ctx: 512, log: m => verbose && console.error(m)});
await zenz.start();
if (zenz.state !== "ready") { console.error("zenz not ready"); process.exit(2); }
const sleep = ms => new Promise(r => setTimeout(r, ms));
for (let i = 0; i < 20; i++) { await zenz.generate("", "てすと").catch(() => {}); }

const cases = fs.readFileSync(path.join(here, "cases.jsonl"), "utf8").split(/\r?\n/).filter(l => l.trim()).map(l => JSON.parse(l)).slice(0, limit);

function editDistance(a, b) {
  a = [...a]; b = [...b];
  let prev = Array.from({length: b.length + 1}, (_, i) => i);
  for (let i = 1; i <= a.length; i++) {
    const cur = [i];
    for (let j = 1; j <= b.length; j++) cur[j] = Math.min(prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + (a[i - 1] === b[j - 1] ? 0 : 1));
    prev = cur;
  }
  return prev[b.length];
}
const charAcc = (got, exp) => Math.max(0, 1 - editDistance(got, exp) / Math.max(1, [...exp].length));
const segBest = s => s.words.map(w => w.surf).join("");
const pct = (n, d) => d ? (100 * n / d).toFixed(1) + "%" : "-";
const quant = (arr, q) => { const a = [...arr].sort((x, y) => x - y); return a.length ? a[Math.min(a.length - 1, Math.floor(a.length * q))] : 0; };
const isHira = s => /^[ぁ-ゟー]+$/u.test(s);

// Function words (attached class) and kana-only words must survive verbatim and in order
function fixedUnits(plan) {
  const out = [];
  for (let i = 0; i < plan.segments.length; i++)
    for (const u of conv.qwUnits(plan, i)) if (!u.edit || isHira(u.text)) out.push(u.text);
  return out;
}
function mangledText(plan, text) {
  let pos = 0;
  for (const u of fixedUnits(plan)) { const at = text.indexOf(u, pos); if (at < 0) return true; pos = at + u.length; }
  return false;
}

const modes = {mozc: {}, zenz: {}};
for (const m of Object.values(modes)) Object.assign(m, {n: 0, top1: 0, chars: 0, cat: {}, q: {elig: 0, repl: 0, mangled: 0, nonjis: 0, n: 0}, legacy: {elig: 0, repl: 0, mangled: 0, nonjis: 0}});
const align = {};
const lat = {gen: [], total: [], typing: []};
const rows = [];

for (const c of cases) {
  const exp = c.expected, ctx = c.context || "";
  const mozcPlan = conv.analyze(c.reading, null);
  let t0 = performance.now();
  let zt = null;
  zenz.cache.clear();
  try { zt = await zenz.generate(ctx, c.reading, 5000); } catch (e) { zt = null; }
  const genMs = performance.now() - t0;
  const mozcBest = mozcPlan.segments.map(segBest).join("");
  const zplan = applyZenz(conv, conv.analyze(c.reading, null), c.reading, zt, null, segBest);
  const zk = zplan.zenz.split(":")[0] + (zplan.zenz.includes(":") ? ":" + zplan.zenz.split(":")[1] : "");
  align[zk] = (align[zk] || 0) + 1;
  const totalMs = performance.now() - t0;
  lat.gen.push(genMs); lat.total.push(totalMs + 0);
  for (const [name, plan] of [["mozc", mozcPlan], ["zenz", zplan]]) {
    const M = modes[name];
    const best = plan.segments.map(segBest).join("");
    const ok = best === exp;
    M.n++; if (ok) M.top1++; M.chars += charAcc(best, exp);
    const k = M.cat[c.category] ||= {n: 0, ok: 0, chars: 0};
    k.n++; if (ok) k.ok++; k.chars += charAcc(best, exp);
    // Qwenese (segment-wise layer)
    const segUnits = plan.segments.map((_, i) => conv.qwUnits(plan, i));
    const elig = segUnits.flat().some(u => u.edit && !isHira(u.text) && /[\p{Script=Han}\p{Script=Katakana}\p{Script=Latin}]/u.test(u.text));
    const q = applyQwenese(editor, segUnits, strength, 12345);
    const qt = q.texts.join("");
    M.q.n++;
    if (elig) { M.q.elig++; if (qt !== best) M.q.repl++; }
    if (mangledText(plan, qt)) M.q.mangled++;
    if (nonJisHan(qt.replace(/[\p{Script=Han}]/gu, ch => best.includes(ch) ? "" : ch))) M.q.nonjis++;
    // legacy: whole-sentence translate of the kanji result (previous behaviour)
    const lq = editor.translate(best, {strength, seed: 12345});
    if (elig) { M.legacy.elig++; if (lq !== best) M.legacy.repl++; }
    if (mangledText(plan, lq)) M.legacy.mangled++;
    if (nonJisHan(lq.replace(/[\p{Script=Han}]/gu, ch => best.includes(ch) ? "" : ch))) M.legacy.nonjis++;
    if (name === "zenz") rows.push({reading: c.reading, ctx, exp, mozc: mozcBest, zenz: best, ok, mode: plan.zenz, q: qt, ms: +genMs.toFixed(1)});
  }
}

// typing simulation: each prefix of a few sentences (llama-server prompt cache can reuse the prefix)
for (const s of ["きょうのてんきはかいせいです", "らいげつのかいぎでしんしょうひんのせつめいをおこないます", "わたしはがっこうにいきます"]) {
  for (let n = 1; n <= s.length; n++) {
    const t0 = performance.now();
    try { await zenz.generate("", s.slice(0, n), 5000); } catch {}
    lat.typing.push(performance.now() - t0);
  }
}

console.log(`Zenzai eval: ${cases.length} cases, variant=${zenz.variant}, threads=${threads}, strength=${strength}`);
console.log(`alignment: ${JSON.stringify(align)}`);
for (const [name, M] of Object.entries(modes)) console.log(`${name.padEnd(5)} top1 ${pct(M.top1, M.n)} (${M.top1}/${M.n})  char-acc ${(100 * M.chars / M.n).toFixed(1)}%`);
console.log("\nper category (top1 mozc -> zenz):");
for (const k of Object.keys(modes.mozc.cat)) {
  const a = modes.mozc.cat[k], b = modes.zenz.cat[k];
  console.log(`  ${k.padEnd(10)} n=${String(a.n).padStart(3)}  ${pct(a.ok, a.n).padStart(6)} -> ${pct(b.ok, b.n).padStart(6)}   char ${(100 * a.chars / a.n).toFixed(1)} -> ${(100 * b.chars / b.n).toFixed(1)}`);
}
console.log("\nQwenese metrics (segment layer | legacy whole-sentence translate), on the zenz result:");
const Z = modes.zenz;
console.log(`  >=1 replacement (of inputs with a content word): ${pct(Z.q.repl, Z.q.elig)} | ${pct(Z.legacy.repl, Z.legacy.elig)}`);
console.log(`  mangled function words / kana-only words:  ${pct(Z.q.mangled, Z.q.n)} | ${pct(Z.legacy.mangled, Z.q.n)}`);
console.log(`  non-JIS Han in output:   ${pct(Z.q.nonjis, Z.q.n)} | ${pct(Z.legacy.nonjis, Z.q.n)}`);
console.log(`\nlatency (zenz request, uncached, ms): p50 ${quant(lat.gen, .5).toFixed(1)}  p95 ${quant(lat.gen, .95).toFixed(1)}  max ${Math.max(...lat.gen).toFixed(1)}  (n=${lat.gen.length})`);
console.log(`latency (typing prefixes, prompt-cache reuse): p50 ${quant(lat.typing, .5).toFixed(1)}  p95 ${quant(lat.typing, .95).toFixed(1)}  (n=${lat.typing.length})`);
if (verbose) for (const r of rows.filter(r => !r.ok)) console.log(`  x ${r.reading} | exp ${r.exp} | zenz ${r.zenz} | mozc ${r.mozc} [${r.mode}]`);
if (outFile) fs.writeFileSync(outFile, JSON.stringify({variant: zenz.variant, align, modes, lat: {p50: quant(lat.gen, .5), p95: quant(lat.gen, .95), typingP50: quant(lat.typing, .5), typingP95: quant(lat.typing, .95)}, rows}, null, 1));
zenz.stop();
process.exit(0);
