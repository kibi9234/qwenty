// node --test server/test   (Zenzai provider: tokenizer, alignment, sanity rules, Qwenese layer, and two private-pipe servers:
// one with Zenzai, one with QWENTY_ZENZ=0. Never touches the installed server or its llama-server.)
import test from "node:test";
import assert from "node:assert/strict";
import net from "node:net";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import {spawn} from "node:child_process";
import {fileURLToPath} from "node:url";
import {ensureCache, loadDict, Converter} from "../converter.mjs";
import {ZenzTokenizer, buildPrompt} from "../zenz.mjs";
import {applyZenz, sanity} from "../zplan.mjs";
import {applyQwenese, isJisHan, nonJisHan, setLexicon} from "../qlayer.mjs";

const here = path.dirname(fileURLToPath(import.meta.url));
const serverDir = path.join(here, "..");
const script = path.join(serverDir, "qwenty-server.mjs");
const cacheDir = fs.mkdtempSync(path.join(os.tmpdir(), "qwenty-zenz-test-"));
const modelFile = fs.readdirSync(path.join(serverDir, "zenz")).filter(f => /\.gguf$/i.test(f)).map(f => path.join(serverDir, "zenz", f))[0];
const haveZenz = !!modelFile && fs.existsSync(path.join(serverDir, "llama", "cpu", "llama-server.exe"));

const sleep = ms => new Promise(r => setTimeout(r, ms));
function ask(pipe, req, timeoutMs = 15000) {
  return new Promise((resolve, reject) => {
    const s = net.connect("\\\\.\\pipe\\" + pipe);
    let buf = "";
    const timer = setTimeout(() => { s.destroy(); reject(new Error("timeout")); }, timeoutMs);
    s.setEncoding("utf8");
    s.on("error", e => { clearTimeout(timer); reject(e); });
    s.on("connect", () => s.write(JSON.stringify(req) + "\n"));
    s.on("data", d => { buf += d; const i = buf.indexOf("\n"); if (i >= 0) { clearTimeout(timer); s.end(); resolve(JSON.parse(buf.slice(0, i))); } });
  });
}
function startServer(name, env) {
  const child = spawn(process.execPath, [script, "--pipe=" + name], {
    env: {...process.env, QWENTY_CACHE: cacheDir, QWENTY_PIPE: name, ...env}, stdio: "ignore", windowsHide: true});
  return child;
}
async function waitReady(name, pred, ms = 60000) {
  const t0 = Date.now();
  for (;;) {
    try { const p = await ask(name, {op: "ping"}, 2000); if (pred(p)) return p; } catch {}
    if (Date.now() - t0 > ms) throw new Error("server not ready: " + name);
    await sleep(50);
  }
}

// ------------------------------------------------------------------------------------------------
let conv;
test.before(async () => {
  const cf = path.join(cacheDir, "mozc-dict.bin");
  await ensureCache(path.join(serverDir, "mozc-dict"), cf);
  conv = new Converter(await loadDict(cf));
});
test.after(() => { fs.rmSync(cacheDir, {recursive: true, force: true}); });

const segBest = s => s.words.map(w => w.surf).join("");
const bestOf = p => p.segments.map(segBest).join("");

test("tokenizer: prompt format and encode/decode round trip", { skip: !haveZenz }, () => {
  const {tok} = ZenzTokenizer.fromGguf(modelFile);
  assert.equal(buildPrompt("きょう", ""), "キョウ");
  assert.equal(buildPrompt("きょう", "私の名前は"), "私の名前はキョウ");
  assert.equal(buildPrompt("a b", ""), "a　b");
  assert.equal([...buildPrompt("あ", "x".repeat(50))].filter(c => c === "x").length, 20, "left context is limited to 20 chars");
  for (const s of ["今日は天気が快晴です", "コンピューター", "abc123", "😀", ""]) assert.equal(tok.decode(tok.encode(s)), s.replace(/\s/g, m => m), s);
  assert.deepEqual(tok.encode("今"), [490]);
});

test("alignment: zenz sentence is mapped onto a lattice path with per-segment structure", () => {
  const reading = "きょうのてんきはかいせいです";
  const plan = conv.analyze(reading, null);
  const a = conv.alignPlan(plan, "今日の天気は快晴です", null);
  assert.ok(a, "aligned");
  assert.equal(a.zenz, "aligned");
  assert.equal(bestOf(a), "今日の天気は快晴です");
  assert.equal(a.segments.map(s => s.reading).join(""), reading);
  const last = a.segments[a.segments.length - 1];
  assert.equal(last.reading, "かいせいです");
  assert.equal(conv.headWord(a, a.segments.length - 1).tail, "です");
  const c = conv.segmentCandidates(a, a.segments.length - 1).map(x => x.text);
  assert.equal(c[0], "快晴です", "zenz surface first");
  assert.ok(c.includes("改正です"), "Mozc candidates follow: " + c.join(" "));
  // explicit boundaries are kept
  const p2 = conv.analyze(reading, [4, 8]);
  const a2 = conv.alignPlan(p2, "今日の天気は快晴です", [4, 8]);
  assert.deepEqual(a2.segments.map(s => s.reading), ["きょうの", "てんきは", "かいせいです"]);
  // kana pass-through (zenz left a word as is) and katakana written text
  const a3 = conv.alignPlan(conv.analyze("ひとやすみする", null), "ひとやすみする", null);
  assert.ok(a3 && bestOf(a3) === "ひとやすみする");
  const a4 = conv.alignPlan(conv.analyze("ぱぴぷぺぽをかう", null), "パピプペポを買う", null);
  assert.ok(a4 && bestOf(a4) === "パピプペポを買う");
  // impossible text -> null; approximate fallback keeps the Mozc readings
  assert.equal(conv.alignPlan(conv.analyze("きょうはあめ", null), "明日は雨だ", null), null);
  const ap = conv.approxPlan(conv.analyze("きょうのてんきはかいせいです", null), "今日の天気は快晴だよ");
  assert.equal(ap.zenz, "approx");
  assert.equal(bestOf(ap), "今日の天気は快晴だよ");
  assert.equal(ap.segments.map(s => s.reading).join(""), "きょうのてんきはかいせいです");
});

test("applyZenz: sanity rules fall back to Mozc", () => {
  const run = (reading, z) => applyZenz(conv, conv.analyze(reading, null), reading, z, null, segBest);
  assert.equal(run("きょうはてんきがかいせいです", "今日は天気が快晴です").zenz, "aligned");
  assert.equal(bestOf(run("きょうはてんきがかいせいです", "今日は天気が快晴です")), "今日は天気が快晴です");
  assert.equal(run("2026ねん12がつ10にち", "2026年12月12日").zenz, "rejected:alnum"); // digits changed -> Mozc
  assert.equal(sanity("2026ねん", "2025年"), "alnum");
  assert.equal(sanity("ふぁいと", "ファイト!!!!!!"), "repeat");
  assert.equal(run("うみ", "うみ").zenz, "rejected:unconverted");
  assert.equal(bestOf(run("うみ", "うみ")), "海");
  assert.equal(run("かいせい", null).zenz, "mozc");
  assert.equal(run("かいせい", "").zenz.startsWith("rejected"), true);
});

test("Qwenese layer: function words stay, JIS preference, forced replacement only with an acceptable candidate", () => {
  assert.ok(isJisHan("今") && !isJisHan("东") && nonJisHan("东京") && !nonJisHan("東京"));
  setLexicon(new Map()); // the mock engine below, not the real meaning dictionary
  const mk = table => ({
    candidates: w => (table[w] || []).map(([target, score], i) => ({id: i, target, score, rank: 1000 + i, spaced: true})),
    hanCandidates: () => [], has: w => !!table[w], extensions: () => []
  });
  const E = (text, edit = true) => ({text, edit});
  const segs = [[E("今日"), E("の", false)], [E("天気"), E("は", false)], [E("快晴"), E("です", false)]];
  const eng = mk({"天気": [["天东", 0.6], ["weather", 0.5]]});
  const r = applyQwenese(eng, segs, 120, 2, {strictJis: true});
  assert.equal(r.replaced, 1);
  assert.equal(r.texts[1], "weatherは", r.texts.join("|"));
  assert.ok(r.texts[0] === "今日の" && r.texts[2] === "快晴です");
  assert.equal(r.nonJis, 0);
  // only non-JIS output is available: strict mode keeps Japanese, default accepts it (script variants are part of the style)
  const onlyBad = mk({"天気": [["天东", 0.6]]});
  assert.equal(applyQwenese(onlyBad, segs, 120, 2, {strictJis: true}).replaced, 0);
  const loose = applyQwenese(onlyBad, segs, 120, 2);
  assert.equal(loose.replaced, 1);
  assert.equal(loose.nonJis, 1);
  // nothing acceptable (below the score threshold) -> unchanged, no forced replacement
  const weak = applyQwenese(mk({"天気": [["weather", 0.2]]}), segs, 200, 1);
  assert.equal(weak.replaced, 0);
  assert.equal(weak.texts.join(""), "今日の天気は快晴です");
  // kana-only words and function words are never looked up
  const asked = [];
  applyQwenese({candidates: w => { asked.push(w); return []; }, has: () => false}, [[E("とても"), E("ありがとう"), E("ます", false)]], 120, 1);
  assert.deepEqual(asked, []);
  // okurigana stays
  const tasty = mk({"美味": [["tasty", 0.9]]});
  const k = applyQwenese(tasty, [[E("美味しかっ"), E("た", false)]], 200, 1);
  assert.ok(k.texts[0] === "美味しかった" || k.texts[0].endsWith("しかった"), k.texts[0]);
  // the meaning dictionary decides: only listed replacements, an empty list keeps the word
  setLexicon(new Map([["天気", new Set(["weather"])], ["快晴", new Set()]]));
  const lx = applyQwenese(mk({"天気": [["天东", 0.6], ["weather", 0.5]], "快晴": [["clear", 0.9]]}), segs, 200, 1);
  assert.equal(lx.texts[1], "weatherは");
  assert.equal(lx.texts[2], "快晴です");
  setLexicon(new Map());
});
// ------------------------------------------------------------------------------------------------
test("server with Zenzai: kanji, alignment, context, Qwenese", { skip: !haveZenz }, async t => {
  const name = "qwenty-ztest-" + process.pid + "-" + Date.now();
  const child = startServer(name, {QWENTY_ZENZ: "1", QWENTY_ZENZ_VARIANT: "cpu"});
  t.after(() => { try { child.kill(); } catch {} });
  const ping = await waitReady(name, p => p.dict === "ready" && p.zenz === "ready", 90000);
  assert.equal(ping.zenzVariant, "cpu");
  const q = {op: "convert", strength: 120, seed: 3, zenzWaitMs: 3000};

  const r = await ask(name, {...q, reading: "きょうはてんきがかいせいです"});
  assert.equal(r.ok, true, JSON.stringify(r));
  assert.ok(r.best.includes("快晴"), r.best);
  assert.ok(r.zenz === "aligned" || r.zenz === "same", r.zenz);
  assert.equal(r.segments.map(s => s.reading).join(""), "きょうはてんきがかいせいです");
  assert.deepEqual(r.segments.map(s => s.candidates[0].text), r.bestSegments, "zenz surface is first in each segment");
  assert.ok(r.qwenese && r.qwenese !== r.best, "Qwenese applied: " + r.qwenese);
  assert.ok(r.qweneseSegments.every((s, i) => /[はがですを]$/.test(r.bestSegments[i]) ? s.endsWith(r.bestSegments[i].slice(-1)) : true));
  const last = r.segments[r.segments.length - 1].candidates.map(c => c.text);
  assert.ok(last.some(x => x.includes("改正")), "Mozc alternatives remain: " + last.join(" "));

  // context disambiguation
  const a = await ask(name, {...q, reading: "はしです", context: "ごはんを食べるときに使う"});
  const b = await ask(name, {...q, reading: "はしです", context: "川にかかっている"});
  assert.ok(a.best.startsWith("箸"), a.best);
  assert.ok(b.best.startsWith("橋"), b.best);
  // candidates op uses the same plan
  const c = await ask(name, {op: "candidates", reading: "はしです", context: "川にかかっている", index: 0, zenzWaitMs: 3000, strength: 120, seed: 3});
  assert.equal(c.candidates[0].text, "橋です");

  // live budget: a never-before-seen reading with a ~0 ms budget answers immediately (Mozc), zenz fills the cache
  const fresh = "あしたのかいぎはなんじからですか";
  const t0 = performance.now();
  const quick = await ask(name, {op: "convert", reading: fresh, strength: 120, seed: 3, zenzWaitMs: 0});
  assert.ok(performance.now() - t0 < 150, "answered quickly");
  assert.ok(quick.ok);
  await sleep(400);
  const second = await ask(name, {op: "convert", reading: fresh, strength: 120, seed: 3, zenzWaitMs: 0});
  assert.equal(second.best, "明日の会議は何時からですか");
  assert.notEqual(second.zenz, "mozc");

  // robustness: weird input never errors
  for (const rd of ["a", "ー", "。。。", "1234", "ぱぴぷ2026ー、。", "あ".repeat(120)]) {
    const x = await ask(name, {...q, zenzWaitMs: 1000, reading: rd});
    assert.equal(x.ok, true, rd + " " + JSON.stringify(x));
    assert.equal(x.segments.map(s => s.reading).join(""), rd);
  }
});

test("server with QWENTY_ZENZ=0 falls back to the Mozc converter", async t => {
  const name = "qwenty-ztest0-" + process.pid + "-" + Date.now();
  const child = startServer(name, {QWENTY_ZENZ: "0"});
  t.after(() => { try { child.kill(); } catch {} });
  const ping = await waitReady(name, p => p.dict === "ready", 60000);
  assert.equal(ping.zenz, "disabled");
  const r = await ask(name, {op: "convert", reading: "きょうはいいてんきです", strength: 120, seed: 1, zenzWaitMs: 1000, context: "メモ"});
  assert.equal(r.ok, true);
  assert.equal(r.best, "今日はいい天気です");
  assert.ok(r.zenz === "off" || r.zenz === "mozc", String(r.zenz));
  assert.ok(r.qwenese);
});

test("llama-server restarts after it dies (fallback in between)", { skip: !haveZenz }, async t => {
  const name = "qwenty-zrestart-" + process.pid + "-" + Date.now();
  const child = startServer(name, {QWENTY_ZENZ_VARIANT: "cpu"});
  t.after(() => { try { child.kill(); } catch {} });
  await waitReady(name, p => p.zenz === "ready", 90000);
  const pidFile = path.join(process.env.LOCALAPPDATA || os.tmpdir(), "Qwenty", "llama-" + name + ".pid");
  const pid = parseInt(fs.readFileSync(pidFile, "utf8"), 10);
  assert.ok(pid > 0);
  process.kill(pid);
  await sleep(300);
  const r = await ask(name, {op: "convert", reading: "きょうはてんきがかいせいです", strength: 120, seed: 1, zenzWaitMs: 50});
  assert.equal(r.ok, true, "still answers (Mozc) while zenz is down");
  await waitReady(name, p => p.zenz === "ready", 60000);
  const r2 = await ask(name, {op: "convert", reading: "きょうはてんきがかいせいです", strength: 120, seed: 1, zenzWaitMs: 3000});
  assert.ok(r2.best.includes("快晴"));
});
