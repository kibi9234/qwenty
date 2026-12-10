// Qwenty engine sidecar. Loads the Qwenese engine once and the Mozc-based kana-kanji converter once, and
// serves newline-delimited JSON over a named pipe (default \\.\pipe\qwenty-engine).
//
// Protocol v1 (kept for compatibility):
//   {"text":"...","strength":80,"seed":123}                       -> {"ok":true,"text":"..."}
// Protocol v2:
//   {"op":"convert","reading":"かいせいです","strength":120,"seed":1,"boundaries":[4],"qcand":true}
//     -> {"ok":true,"reading":...,"cuts":[4],"segments":[{"reading":"かいせい","start":0,"end":4,
//          "candidates":[{"text":"改正","kind":"kanji"},...,{"text":"correction","kind":"qwenese"},...]}],
//         "best":"改正です","bestSegments":[...],"qwenese":"correctionです","qweneseSegments":[...]}
//   {"op":"candidates","reading":...,"boundaries":[...],"index":1,"strength":..,"seed":..}
//     -> {"ok":true,"index":1,"reading":"...","candidates":[...]}   (full list incl. Qwenese entries)
//   {"op":"ping"}  -> {"ok":true,"dict":"ready|loading|error","engine":"ready|loading|error"}
//   While the dictionary is still loading, convert/candidates answer {"ok":false,"error":"loading"}.
// `boundaries` are interior cut offsets (UTF-16 units) into the reading, e.g. [4,5] splits 3 segments.
//
// Environment / CLI:  QWENTY_PIPE or --pipe=NAME (a bare name or a full \\.\pipe\ path),
//                     QWENTY_CACHE (cache dir), QWENTY_DICT (dictionary dir), QWENTY_NO_ENGINE=1 (skip Qwenese engine).
import net from "node:net";
import fs from "node:fs";
import path from "node:path";
import os from "node:os";
import {readFile} from "node:fs/promises";
import {fileURLToPath} from "node:url";
import {ensureCache, loadDict, Converter, hiraToKata} from "./converter.mjs";
import {Zenz} from "./zenz.mjs";
import {applyQwenese} from "./qlayer.mjs";
import {applyZenz} from "./zplan.mjs";
import {execFileSync} from "node:child_process";

const here = path.dirname(fileURLToPath(import.meta.url));
let pipeName = process.env.QWENTY_PIPE || "qwenty-engine";
for (const a of process.argv.slice(2)) if (a.startsWith("--pipe=")) pipeName = a.slice(7);
const PIPE = /^\\\\[.?]\\pipe\\/.test(pipeName) ? pipeName : "\\\\.\\pipe\\" + pipeName;
const IDLE_MS = 30 * 60 * 1000;
const MAX_LINE = 1 << 20;
const MAX_READING = 400;
const QCAND_BUDGET_MS = 10;   // convert: time allowed for per-segment Qwenese candidates (rest via "candidates" op)
const ZENZ_ENABLED = process.env.QWENTY_ZENZ !== "0" && !process.argv.includes("--zenz=0");
const ZENZ_WAIT_MS = 60;      // live convert: how long to wait for Zenzai before answering with the Mozc result
const ZENZ_WAIT_MAX = 3000;

const dataRoot = process.env.LOCALAPPDATA || process.env.TEMP || ".";
const logDir = path.join(dataRoot, "Qwenty");
const logFile = path.join(logDir, pipeName === "qwenty-engine" ? "server.log" : "server-" + pipeName.replace(/[^\w.-]/g, "_") + ".log");
const cacheDir = process.env.QWENTY_CACHE || path.join(logDir, "cache");
const dictDir = process.env.QWENTY_DICT || path.join(here, "mozc-dict");
const cacheFile = path.join(cacheDir, "mozc-dict.bin");

function log(msg) {
  try {
    fs.mkdirSync(logDir, {recursive: true});
    try { if (fs.statSync(logFile).size > 64 * 1024) fs.renameSync(logFile, logFile + ".old"); } catch {}
    fs.appendFileSync(logFile, `${new Date().toISOString()} ${msg}\n`);
  } catch {}
}

let editor = null, loadError = null;
let zenz = null;
let conv = null, dictState = "loading", dictError = null;
let lastActive = Date.now();
let markReady; const ready = new Promise(r => { markReady = r; });

const server = net.createServer(socket => {
  lastActive = Date.now();
  socket.setEncoding("utf8");
  let buf = "";
  let chain = Promise.resolve(); // keeps responses in request order within a connection
  socket.on("error", () => {});
  socket.on("data", chunk => {
    buf += chunk;
    if (buf.length > MAX_LINE) { socket.destroy(); return; }
    let i;
    while ((i = buf.indexOf("\n")) >= 0) {
      const line = buf.slice(0, i).trim();
      buf = buf.slice(i + 1);
      if (line) chain = chain.then(async () => {
        const v2 = /"op"\s*:/.test(line);
        if (!v2) await ready; // v1 waits for the Qwenese engine; v2 ops answer immediately
        const out = await handle(line);
        if (!socket.destroyed) socket.write(out + "\n");
      });
    }
  });
});

// ---------------------------------------------------------------------------------------------
function clampStrength(v) { return Math.max(0, Math.min(200, Number.isFinite(v) ? v : 80)); }
function seedOf(v) { return (Number.isFinite(v) ? v : Math.random() * 4294967296) >>> 0; }
const hasHan = s => /\p{Script=Han}/u.test(s);
const isAllHira = s => /^[\u3041-\u309f\u30fc]+$/u.test(s);

async function handle(line) {
  lastActive = Date.now();
  try {
    const req = JSON.parse(line);
    if (req && typeof req.op === "string") return JSON.stringify(await handleV2(req));
    if (loadError) return JSON.stringify({ok: false, error: "engine load failed: " + loadError});
    if (!editor) return JSON.stringify({ok: false, error: "engine not ready"});
    const text = editor.translate(String(req.text ?? ""), {strength: clampStrength(req.strength), seed: seedOf(req.seed)});
    return JSON.stringify({ok: true, text});
  } catch (e) {
    return JSON.stringify({ok: false, error: String(e && e.message || e)});
  }
}

// small LRU of analysed plans: key -> plan
const planCache = new Map();
// The plan is the Mozc analysis, replaced by the Zenzai-aligned plan when zenz has an answer (zenzText).
function planFor(reading, cuts, zenzText) {
  const key = reading + "\u0000" + (cuts ? cuts.join(",") : "") + "\u0000" + (zenzText || "");
  let p = planCache.get(key);
  if (p) { planCache.delete(key); planCache.set(key, p); return p; }
  p = applyZenz(conv, conv.analyze(reading, cuts), reading, zenzText, cuts, segBestText);
  planCache.set(key, p);
  if (planCache.size > 16) planCache.delete(planCache.keys().next().value);
  return p;
}

const MAX_CONTEXT = 20;
function parseContext(c) { return typeof c === "string" ? [...c].slice(-MAX_CONTEXT).join("") : ""; }

// Zenzai result for (context, reading) within waitMs (null = not available; the request keeps running to fill the cache).
async function zenzFor(reading, context, waitMs) {
  if (!zenz || !ZENZ_ENABLED) return null;
  // zenz is trained on kana + a few symbols; skip pure ASCII / symbol-only input
  if (!/[ぁ-ゖァ-ヺ]/.test(reading)) return null;
  const t = await zenz.convert(context, reading, waitMs);
  if (!t || t.length > reading.length * 3 + 12 || /[-]/.test(t)) return null;
  return t;
}

function parseCuts(b, n) {
  if (b === undefined || b === null) return null;
  if (!Array.isArray(b)) throw new Error("boundaries must be an array");
  return b.filter(x => Number.isInteger(x) && x > 0 && x < n).sort((x, y) => x - y);
}

function segBestText(seg) { return seg.words.map(w => w.surf).join(""); }

// Word-level Qwenese entries for one segment: engine.candidates for the head word (+ the attached tail),
// falling back to a few translate() variants when the word is not in the engine vocabulary.
function qweneseForSegment(plan, i, ctx, max = 3) {
  const out = [], seen = new Set();
  if (!editor || ctx.strength <= 0) return out;
  const {word, tail} = conv.headWord(plan, i);
  if (!word || isAllHira(word)) return out;
  const add = t => {
    if (!t || t === word) return;
    const k = (t + tail).toLowerCase();
    if (seen.has(k)) return;
    seen.add(k); out.push(t + tail);
  };
  try {
    // the layer's own gates decide (score threshold, fragments, compounds split into words, ...): a few seeds give the variants
    for (let k = 0; k < 8 && out.length < max; k++) {
      const r = applyQwenese(editor, [[{text: word, edit: true}]], 200, (ctx.seed + k * 7919) >>> 0, {minReplace: 1, minRatio: 1});
      add(r.texts[0].trim());
    }
  } catch {}
  return out;
}

// Qwenese over the segments' content words (function words stay as they are); null when disabled.
// 簡体字なども Qwenese らしさの一部なので既定で許可する (JIS 外の字は先に JIS 内の候補を試した後で使う)
function liveQwenese(plan, strength, seed, minReplace = 1, allowNonJis = true) {
  if (!editor || strength <= 0) return null;
  try {
    const segs = plan.segments.map((_, i) => conv.qwUnits(plan, i));
    return applyQwenese(editor, segs, strength, seed, {minReplace, allowNonJis}).texts;
  } catch { return null; }
}

// Interleave: top 3 kanji, then Qwenese entries, then the rest (hiragana / katakana last).
function mergeCandidates(base, qs, liveChoice, bestText) {
  const out = [], seen = new Set();
  const push = (text, kind) => { if (text && !seen.has(text)) { seen.add(text); out.push({text, kind}); } };
  const qlist = [];
  if (liveChoice && liveChoice.trim() !== bestText) qlist.push(liveChoice.trim());
  for (const q of qs) if (!qlist.includes(q)) qlist.push(q);
  let kn = 0, inserted = false;
  const flush = () => { if (!inserted) { inserted = true; for (const q of qlist) push(q, "qwenese"); } };
  for (const c of base) {
    if (!inserted && c.kind !== "kanji") flush();
    if (!inserted && kn >= 3) flush();
    push(c.text, c.kind);
    if (c.kind === "kanji") kn++;
  }
  flush();
  return out.slice(0, 40);
}

function segmentList(plan, i, ctx, withQ, qLive) {
  const base = conv.segmentCandidates(plan, i);
  if (!withQ) return base;
  const qs = qweneseForSegment(plan, i, ctx);
  return mergeCandidates(base, qs, qLive, segBestText(plan.segments[i]));
}

async function handleV2(req) {
  const op = req.op;
  if (op === "ping") return {ok: true, dict: dictState, engine: editor ? "ready" : loadError ? "error" : "loading", pipe: PIPE,
                             zenz: ZENZ_ENABLED ? (zenz ? zenz.state : "off") : "disabled", zenzVariant: zenz && zenz.variant || null};
  if (op === "quit" && process.env.QWENTY_ALLOW_QUIT === "1") { setTimeout(() => process.exit(0), 100); return {ok: true}; } // for tests
  if (op !== "convert" && op !== "candidates") return {ok: false, error: "unknown op"};
  if (dictState === "loading") return {ok: false, error: "loading"};
  if (dictState !== "ready") return {ok: false, error: "dictionary load failed: " + dictError};
  const reading = String(req.reading ?? "");
  if (!reading) return {ok: false, error: "empty reading"};
  if (reading.length > MAX_READING) return {ok: false, error: "reading too long"};
  const strength = clampStrength(req.strength), seed = seedOf(req.seed);
  const cuts = parseCuts(req.boundaries, reading.length);
  const t0 = performance.now();
  const context = parseContext(req.context);
  const waitMs = Math.max(0, Math.min(ZENZ_WAIT_MAX, Number.isFinite(req.zenzWaitMs) ? req.zenzWaitMs : ZENZ_WAIT_MS));
  const useZenz = req.zenz !== false;
  const zenzText = useZenz ? await zenzFor(reading, context, waitMs) : null;
  const zenzPending = useZenz && zenzText === null && !!zenz && zenz.isPending(context, reading);
  const plan = planFor(reading, cuts && cuts.length ? cuts : null, zenzText);
  const segs = plan.segments;
  if (!segs.length) return {ok: false, error: "no conversion"};
  const bestSegs = segs.map(segBestText);
  const best = bestSegs.join("");
  const qParts = liveQwenese(plan, strength, seed);
  let variantCache = null;
  const ctx = {text: best, strength, seed, variants() {
    if (!variantCache) {
      variantCache = [];
      for (let k = 1; k <= 8; k++) { const p = liveQwenese(plan, Math.max(strength, 150), (seed + k * 7919) >>> 0, 0, true); if (p) variantCache.push(p); }
    }
    return variantCache;
  }};

  if (op === "candidates") {
    const idx = Number.isInteger(req.index) ? req.index : -1;
    if (idx < 0 || idx >= segs.length) return {ok: false, error: "bad index"};
    return {ok: true, index: idx, reading: segs[idx].reading,
            candidates: segmentList(plan, idx, ctx, req.qcand !== false, qParts && qParts[idx]),
            ms: +(performance.now() - t0).toFixed(2)};
  }

  const wantQ = req.qcand !== false && !!editor;
  const segments = [];
  const tq = performance.now();
  for (let i = 0; i < segs.length; i++) {
    const withQ = wantQ && performance.now() - tq < QCAND_BUDGET_MS;
    segments.push({reading: segs[i].reading, start: segs[i].s, end: segs[i].e,
                   candidates: segmentList(plan, i, ctx, withQ, qParts && qParts[i]), ...(!withQ ? {partial: true} : {})});
  }
  const res = {ok: true, reading, cuts: plan.cuts, segments, best, bestSegments: bestSegs, zenz: zenzPending ? "pending" : plan.zenz};
  if (qParts) { res.qwenese = qParts.join(""); res.qweneseSegments = qParts; }
  res.ms = +(performance.now() - t0).toFixed(2);
  return res;
}

// ---------------------------------------------------------------------------------------------
server.on("error", e => {
  if (e.code === "EADDRINUSE") process.exit(0); // another server is already running on this pipe
  log("server error: " + e.message);
  process.exit(1);
});

async function loadConverter() {
  const t0 = Date.now();
  try {
    const r = await ensureCache(dictDir, cacheFile);
    if (r.built) log(`dictionary cache built in ${r.ms} ms (${r.entries} entries)`);
    const t1 = Date.now();
    const dict = await loadDict(cacheFile);
    conv = new Converter(dict);
    dictState = "ready";
    startZenz();
    log(`dictionary loaded in ${Date.now() - t1} ms (total ${Date.now() - t0} ms, ${(dict.bytes / 1048576).toFixed(0)} MiB)`);
  } catch (e) {
    dictState = "error";
    dictError = String(e && e.message || e);
    log("dictionary load failed: " + dictError);
  }
}

async function loadEngine() {
  if (process.env.QWENTY_NO_ENGINE === "1") { loadError = "disabled"; markReady(); return; }
  try {
    const {load} = await import("./vendor/engine.js");
    const data = new URL("./data/", import.meta.url);
    editor = await load({
      async read(file) {
        const b = await readFile(new URL(file, data));
        return b.buffer.slice(b.byteOffset, b.byteOffset + b.byteLength);
      }
    });
    log("engine loaded");
  } catch (e) {
    loadError = String(e && e.message || e);
    log("engine load failed: " + loadError);
  }
  markReady();
}

server.listen(PIPE, () => {
  log("listening pid=" + process.pid + " pipe=" + PIPE);
  loadConverter();
  loadEngine();
});

setInterval(() => {
  if (Date.now() - lastActive > IDLE_MS) { log("idle exit"); process.exit(0); }
}, 60 * 1000).unref();
function startZenz() {
  if (!ZENZ_ENABLED) { log("zenz disabled (QWENTY_ZENZ=0)"); return; }
  try {
    const pidFile = path.join(logDir, "llama-" + pipeName.replace(/[^\w.-]/g, "_") + ".pid");
    killStale(pidFile);
    const cores = (os.availableParallelism ? os.availableParallelism() : 4);
    zenz = new Zenz({
      dir: here, cacheDir, log, variant: process.env.QWENTY_ZENZ_VARIANT || "auto",
      threads: +process.env.QWENTY_ZENZ_THREADS || Math.max(2, Math.min(6, cores >> 1)), model: process.env.QWENTY_ZENZ_MODEL || undefined,
      ctx: 512, onSpawn(pid) { try { fs.writeFileSync(pidFile, String(pid)); } catch {} }
    });
    zenz.start();
    setInterval(() => { try { zenz.ensureRunning(); } catch {} }, 2000).unref(); // restart llama-server if it died
  } catch (e) { log("zenz init failed: " + (e && e.message || e)); }
}
// An earlier server that was killed hard may have left its llama-server running: stop it (only if the pid is still a llama-server).
function killStale(pidFile) {
  try {
    const pid = parseInt(fs.readFileSync(pidFile, "utf8"), 10);
    if (!pid) return;
    const out = execFileSync("tasklist", ["/FI", "PID eq " + pid, "/FO", "CSV", "/NH"], {encoding: "utf8", windowsHide: true, timeout: 3000});
    if (/llama-server\.exe/i.test(out)) { process.kill(pid); log("killed stale llama-server pid=" + pid); }
    fs.rmSync(pidFile, {force: true});
  } catch {}
}
function shutdown() { try { if (zenz) zenz.stop(); } catch {} }
process.on("exit", shutdown);
process.on("SIGINT", () => process.exit(0));
process.on("SIGTERM", () => process.exit(0));
process.on("uncaughtException", e => log("uncaught: " + (e && e.stack || e)));
