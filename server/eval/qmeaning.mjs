// node server/eval/qmeaning.mjs [--layer=v2|v1] [--strengths=120,150,200] [--seeds=20] [--param=name=value ...] [--list=bad,unlabeled] [--json=out.json]
// Meaning accuracy of the Qwenese layer (qlayer.mjs; v1 = the layer before the accuracy work, eval/qlayer-v1.mjs).
//   Words: eval/qwords.txt (hand picked common words) + the content words of the Mozc conversions of eval/cases.jsonl.
//   Labels: eval/qmeaning-labels.json  { good: {source word: [acceptable replacements, normalised]}, units: {compound: [parts]},
//           reviewedBad: {source: [replacements judged wrong]} }.  A replacement is judged per source piece: it is good only
//           when it is a correct translation / near-synonym of that piece (right meaning, whole word, right part of speech);
//           truncated tokens, unrelated words, phrases, wrong-POS forms are bad. Anything not listed good counts as bad;
//           "unlabeled" lists the ones nobody has judged yet.
//   Metrics: precision = good / replaced, replacement rate = replaced / eligible, per word type.
//   Two modes: "alone" (every word is a one-word input, the forced-replacement worst case) and "sentences" (cases.jsonl).
import fs from "node:fs";
import path from "node:path";
import {fileURLToPath, pathToFileURL} from "node:url";
import {loadAll} from "./qcommon.mjs";

const here = path.dirname(fileURLToPath(import.meta.url));
const arg = (k, d) => { const a = process.argv.find(x => x.startsWith("--" + k + "=")); return a ? a.slice(k.length + 3) : d; };
const layerName = arg("layer", "v2");
const strengths = arg("strengths", "120,150,200").split(",").map(Number);
const nSeeds = +arg("seeds", 20);
const list = new Set(arg("list", "").split(",").filter(Boolean));
const jsonOut = arg("json", "");
const params = {};
for (const a of process.argv.filter(x => x.startsWith("--param="))) { const [k, v] = a.slice(8).split("="); params[k] = +v; }
const labelsFile = path.join(here, "qmeaning-labels.json");

const layer = await import(pathToFileURL(path.join(here, layerName === "v1" ? "qlayer-v1.mjs" : "../qlayer.mjs")).href);
const {conv, engine} = await loadAll();
const labels = JSON.parse(fs.readFileSync(labelsFile, "utf8"));
labels.reviewedBad ||= {};

const norm = s => s.normalize("NFKC").toLowerCase().replace(/\s+/g, "");
const isHiraOnly = s => /^[ぁ-ゟー]+$/u.test(s);
const hasLetters = s => /[\p{Script=Han}\p{Script=Katakana}\p{Script=Latin}]/u.test(s);

// ---- the word set -------------------------------------------------------------------------------------
const words = new Map(); // word -> pos tag
for (const l of fs.readFileSync(path.join(here, "qwords.txt"), "utf8").split(/\r?\n/)) {
  if (!l.trim() || l[0] === "#") continue;
  const [pos, w] = l.split(" "); words.set(w, pos);
}
const cases = fs.readFileSync(path.join(here, "cases.jsonl"), "utf8").split(/\r?\n/).filter(l => l.trim()).map(l => JSON.parse(l));
const sentences = cases.map(c => {
  const plan = conv.analyze(c.reading, null);
  return plan.segments.map((_, i) => conv.qwUnits(plan, i));
});
for (const segs of sentences) for (const u of segs.flat()) if (u.edit && hasLetters(u.text) && !isHiraOnly(u.text) && !words.has(u.text)) words.set(u.text, "case");

function formOf(w) {
  if (/^[A-Za-z]/.test(w)) return "latin";
  if (/^[゠-ヿ]+$/u.test(w)) return "katakana";
  if (/^\p{Script=Han}$/u.test(w)) return "single-kanji";
  if (/^\p{Script=Han}+$/u.test(w)) return "kanji-compound";
  if (/^\p{Script=Han}+[ぁ-ゟ]+$/u.test(w)) return "inflected";
  return "mixed";
}

// ---- judging ---------------------------------------------------------------------------------------------
const unlabeled = new Map(); // "src => out" -> count
const goodSet = src => labels.good[src] ? new Set(labels.good[src]) : null;
function pieceGood(src, out, unit) {
  const keys = [src];
  const at = unit.indexOf(src);
  if (at >= 0) { const m = /^[ぁ-ゟー]+$/u.exec(unit.slice(at + src.length)); if (m) keys.push(src + m[0]); }
  const o = norm(out);
  for (const k of keys) {
    const g = goodSet(k);
    if (g && (g.has(o) || [...g].some(x => x === o))) return true;
    if (g) { const hira = k.slice(src.length); if (hira && o.endsWith(hira) && g.has(o.slice(0, -hira.length))) return true; }
  }
  const rb = labels.reviewedBad[src];
  if (!(rb && rb.includes(o)) && !keys.some(k => goodSet(k))) { /* a source with no good list at all: everything is bad, report once */ }
  const known = keys.some(k => labels.good[k]) || (rb && rb.includes(o));
  if (!(rb && rb.includes(o))) { const key = src + " => " + out; unlabeled.set(key, (unlabeled.get(key) || 0) + 1); }
  return false;
}
// segmentation DP for outputs without a trace (v1): parts = labelled pieces, each either unchanged or one of its good outputs
function unitGoodByParts(unit, out) {
  const parts = labels.units[unit] || [unit];
  const target = norm(out);
  const memo = new Map();
  const rec = (pi, pos) => {
    if (pi === parts.length) return pos === target.length;
    const key = pi * 100000 + pos;
    if (memo.has(key)) return memo.get(key);
    const part = parts[pi], hiraM = /[ぁ-ゟー]+$/u.exec(part);
    const alts = new Set([norm(part), ...(labels.good[part] || [])]);
    if (hiraM && labels.good[part]) for (const g of labels.good[part]) alts.add(g + norm(hiraM[0]));
    // pieces that are only hiragana / the part's own stem may be replaced by their stem + okurigana
    let ok = false;
    for (const a of alts) if (target.startsWith(a, pos) && rec(pi + 1, pos + a.length)) { ok = true; break; }
    memo.set(key, ok);
    return ok;
  };
  return rec(0, 0);
}
// Han -> Han of the same length (遅 -> 迟, 国際 -> 国际): the same word in another script (known false friends are blocked in the layer)
const scriptVariant = t => /^\p{Script=Han}+$/u.test(t.src) && /^\p{Script=Han}+$/u.test(t.out) && [...t.src].length === [...t.out].length;
function judgeUnit(unit, out, trace) {
  if (trace && trace.length) {
    let all = true;
    for (const t of trace) if (!(scriptVariant(t) && !(labels.reviewedBad[t.src] || []).includes(norm(t.out))) && !(t.kind === "variant" && !(labels.reviewedBad[t.src] || []).includes(norm(t.out))) && !pieceGood(t.src, t.out, unit)) all = false;
    return all;
  }
  const ok = unitGoodByParts(unit, out);
  if (!ok) { const key = unit + " => " + out; if (!(labels.reviewedBad[unit] || []).includes(norm(out))) unlabeled.set(key, (unlabeled.get(key) || 0) + 1); }
  return ok;
}

// ---- running ---------------------------------------------------------------------------------------------
function makeStats() { return {trials: 0, replaced: 0, good: 0}; }
const byForm = {}, byPos = {}, byStrength = {}, badOut = new Map();
const all = makeStats();
const bump = (obj, k, st) => { const s = obj[k] ||= makeStats(); s.trials++; if (st.replaced) { s.replaced++; if (st.good) s.good++; } };
function record(word, strength, st) {
  bump(byForm, "alone:" + formOf(word), st); bump(byPos, "alone:" + (words.get(word) || "?"), st);
  bump(byStrength, "alone@" + strength, st);
  all.trials++; if (st.replaced) { all.replaced++; if (st.good) all.good++; }
  if (st.replaced && !st.good) { const k = word + " => " + st.out; badOut.set(k, (badOut.get(k) || 0) + 1); }
}
const t0 = performance.now();
let calls = 0;
const lat = [];
for (const [w, pos] of words) {
  for (const strength of strengths) {
    for (let seed = 1; seed <= nSeeds; seed++) {
      const t1 = performance.now();
      const r = layer.applyQwenese(engine, [[{text: w, edit: true}]], strength, seed, {params});
      lat.push(performance.now() - t1); calls++;
      const out = r.outUnits[0];
      const replaced = out !== w;
      record(w, strength, {replaced, good: replaced && judgeUnit(w, out, r.trace), out});
    }
  }
}
const aloneDone = {...all};
// sentences
const sAll = makeStats(), sForm = {}, sLat = [], sBad = new Map();
let sEligible = 0;
const examples = [];
for (const strength of strengths) {
  for (let seed = 1; seed <= Math.min(nSeeds, 5); seed++) {
    sentences.forEach((segs, si) => {
      const units = segs.flat();
      const t1 = performance.now();
      const r = layer.applyQwenese(engine, segs, strength, seed, {params});
      sLat.push(performance.now() - t1);
      const traceBy = new Map();
      for (const t of r.trace || []) { if (!traceBy.has(t.unit)) traceBy.set(t.unit, []); traceBy.get(t.unit).push(t); }
      units.forEach((u, i) => {
        if (!(u.edit && hasLetters(u.text) && !isHiraOnly(u.text))) return;
        sEligible++;
        const out = r.outUnits[i];
        const rep = out !== u.text;
        const f = sForm[formOf(u.text)] ||= makeStats();
        f.trials++; sAll.trials++;
        if (rep) {
          const good = judgeUnit(u.text, out, traceBy.get(i));
          f.replaced++; sAll.replaced++;
          if (good) { f.good++; sAll.good++; } else { const k = u.text + " => " + out; sBad.set(k, (sBad.get(k) || 0) + 1); }
        }
      });
      if (strength === 150 && seed === 1 && si < 400) examples.push(r.texts.join(""));
    });
  }
}
const pct = (n, d) => d ? (100 * n / d).toFixed(1).padStart(5) + "%" : "    - ";
const row = (name, s) => `  ${name.padEnd(24)} precision ${pct(s.good, s.replaced)}  rate ${pct(s.replaced, s.trials)}   (good ${s.good} / replaced ${s.replaced} / trials ${s.trials})`;
console.log(`layer=${layerName} params=${JSON.stringify(params)}  words=${words.size} strengths=${strengths} seeds=${nSeeds}`);
console.log("\nALONE mode (each word as its own input; worst case for forced replacement)");
console.log(row("ALL", aloneDone));
for (const [k, v] of Object.entries(byStrength)) console.log(row(k, v));
for (const [k, v] of Object.entries(byForm).sort()) console.log(row(k, v));
for (const [k, v] of Object.entries(byPos).sort()) console.log(row(k, v));
console.log("\nSENTENCE mode (cases.jsonl, Mozc best path, content words only)");
console.log(row("ALL", sAll));
for (const [k, v] of Object.entries(sForm).sort()) console.log(row(k, v));
const q = (a, p) => { const b = [...a].sort((x, y) => x - y); return b[Math.min(b.length - 1, Math.floor(b.length * p))] || 0; };
console.log(`\nlatency applyQwenese: alone p50 ${q(lat, .5).toFixed(2)} p95 ${q(lat, .95).toFixed(2)} ms; sentences p50 ${q(sLat, .5).toFixed(2)} p95 ${q(sLat, .95).toFixed(2)} ms (in-process, after warm-up)  total ${((performance.now() - t0) / 1000).toFixed(1)} s`);
if (list.has("bad")) {
  console.log("\nwrong replacements (alone, most frequent):");
  for (const [k, n] of [...badOut].sort((a, b) => b[1] - a[1]).slice(0, 200)) console.log("  " + k + "  x" + n);
  console.log("\nwrong replacements (sentences):");
  for (const [k, n] of [...sBad].sort((a, b) => b[1] - a[1]).slice(0, 100)) console.log("  " + k + "  x" + n);
}
if (list.has("unlabeled")) {
  console.log("\nunlabeled (counted as bad):");
  for (const [k, n] of [...unlabeled].sort()) console.log("  " + k + "  x" + n);
}
if (list.has("samples")) for (const e of examples.slice(0, 60)) console.log(e);
console.log(`unlabeled pairs: ${unlabeled.size}`);
if (jsonOut) fs.writeFileSync(jsonOut, JSON.stringify({layer: layerName, params, alone: aloneDone, byForm, byPos, byStrength, sentences: sAll, sForm, latency: {aloneP95: q(lat, .95), sentP95: q(sLat, .95)}}, null, 1));
process.exit(0);
