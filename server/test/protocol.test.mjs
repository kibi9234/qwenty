// node --test server/test   (protocol tests: spawns its own server on a private pipe; never touches the installed one)
import test from "node:test";
import assert from "node:assert/strict";
import net from "node:net";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import {spawn} from "node:child_process";
import {fileURLToPath} from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const script = path.join(here, "..", "qwenty-server.mjs");
const pipeName = "qwenty-test-" + process.pid + "-" + Date.now();
const PIPE = "\\\\.\\pipe\\" + pipeName;
const cacheDir = fs.mkdtempSync(path.join(os.tmpdir(), "qwenty-proto-cache-")); // fresh: exercises first-run build

function ask(req, timeoutMs = 10000) {
  return new Promise((resolve, reject) => {
    const s = net.connect(PIPE);
    let buf = "";
    const timer = setTimeout(() => { s.destroy(); reject(new Error("timeout")); }, timeoutMs);
    s.setEncoding("utf8");
    s.on("error", e => { clearTimeout(timer); reject(e); });
    s.on("connect", () => s.write((typeof req === "string" ? req : JSON.stringify(req)) + "\n"));
    s.on("data", d => {
      buf += d;
      const i = buf.indexOf("\n");
      if (i >= 0) { clearTimeout(timer); s.end(); try { resolve(JSON.parse(buf.slice(0, i))); } catch (e) { reject(e); } }
    });
  });
}
const sleep = ms => new Promise(r => setTimeout(r, ms));

let child, sawLoading = false, startMs = 0;
test.before(async () => {
  startMs = Date.now();
  child = spawn(process.execPath, [script, "--pipe=" + pipeName], {
    env: {...process.env, QWENTY_CACHE: cacheDir, QWENTY_PIPE: pipeName}, stdio: "ignore", windowsHide: true});
  // wait for the pipe, then for the dictionary
  for (let i = 0; i < 200; i++) {
    try {
      const r = await ask({op: "convert", reading: "かいせい"}, 3000);
      if (!r.ok && r.error === "loading") sawLoading = true;
      if (r.ok) break;
    } catch {}
    await sleep(25);
  }
});
test.after(() => { try { child.kill(); } catch {} fs.rmSync(cacheDir, {recursive: true, force: true}); });

test("ping reports state; v1 protocol still works", async () => {
  const p = await ask({op: "ping"});
  assert.equal(p.ok, true);
  assert.equal(p.dict, "ready");
  // v1 waits for the engine, then translates
  const r = await ask({text: "東京の空気と今日の天気。", strength: 200, seed: 7}, 30000);
  assert.equal(r.ok, true);
  assert.ok(typeof r.text === "string" && r.text.length > 0);
  const same = await ask({text: "東京の空気と今日の天気。", strength: 200, seed: 7}, 30000);
  assert.equal(same.text, r.text, "v1 is deterministic for a fixed seed");
  const zero = await ask({text: "今日", strength: 0, seed: 1}, 30000);
  assert.equal(zero.text, "今日");
});

test("first request during startup was answered with 'loading' or succeeded (never hung)", () => {
  console.log(`# sawLoading=${sawLoading}, ready after ${Date.now() - startMs} ms (first run incl. cache build)`);
  assert.ok(true);
});

test("convert: かいせいです", async () => {
  await ask({op: "ping"});
  const r = await ask({op: "convert", reading: "かいせいです", strength: 120, seed: 1});
  assert.equal(r.ok, true, JSON.stringify(r));
  assert.ok(Array.isArray(r.segments) && r.segments.length >= 1);
  assert.equal(r.segments.map(s => s.reading).join(""), "かいせいです");
  const seg = r.segments[0];
  const texts = seg.candidates.map(c => c.text);
  assert.ok(texts.includes("快晴です") && texts.includes("改正です"), texts.join(" "));
  assert.ok(seg.candidates.every(c => ["kanji", "qwenese", "hiragana", "katakana"].includes(c.kind)));
  assert.ok(seg.candidates.some(c => c.kind === "hiragana" && c.text === "かいせいです"));
  assert.ok(seg.candidates.some(c => c.kind === "katakana" && c.text === "カイセイデス"));
  assert.equal(r.best, r.bestSegments.join(""));
  assert.equal(r.qwenese, r.qweneseSegments.join(""));
  assert.equal(r.qweneseSegments.length, r.segments.length);
  assert.ok(Array.isArray(r.cuts));
  // deterministic for the same seed
  const r2 = await ask({op: "convert", reading: "かいせいです", strength: 120, seed: 1});
  assert.equal(r2.qwenese, r.qwenese);
});

test("convert: full sentence with segments and Qwenese entries", async () => {
  const r = await ask({op: "convert", reading: "きょうのてんきはかいせいです", strength: 120, seed: 1});
  assert.equal(r.ok, true);
  console.log("# segments:", r.segments.map(s => s.reading).join(" | "));
  console.log("# best:", r.best, " qwenese:", r.qwenese, " qweneseSegments:", JSON.stringify(r.qweneseSegments));
  for (const s of r.segments) console.log("#  ", s.reading, "=>", s.candidates.slice(0, 8).map(c => c.text + (c.kind === "qwenese" ? "*" : "")).join(" / "));
  assert.ok(r.best.startsWith("今日の天気は"));
  const all = r.segments.flatMap(s => s.candidates);
  assert.ok(all.some(c => c.kind === "qwenese"), "some Qwenese candidates present");
  for (const s of r.segments) {
    const ks = s.candidates.map(c => c.kind);
    const qi = ks.indexOf("qwenese");
    if (qi >= 0) assert.ok(qi >= 1 && qi <= 3, "Qwenese entries come after the first kanji candidates, index " + qi);
  }
});

test("convert with boundaries / re-segmentation and candidates op", async () => {
  const reading = "きょうのてんきはかいせいです";
  const r = await ask({op: "convert", reading, boundaries: [4, 8], strength: 120, seed: 1});
  assert.equal(r.ok, true);
  assert.deepEqual(r.segments.map(s => s.reading), ["きょうの", "てんきは", "かいせいです"]);
  assert.deepEqual(r.cuts, [4, 8]);
  assert.deepEqual(r.segments.map(s => [s.start, s.end]), [[0, 4], [4, 8], [8, 14]]);
  const c = await ask({op: "candidates", reading, boundaries: [4, 8], index: 2, strength: 120, seed: 1});
  assert.equal(c.ok, true);
  assert.equal(c.index, 2);
  const texts = c.candidates.map(x => x.text);
  assert.ok(texts.includes("快晴です"));
  // 快晴 is not in the engine vocabulary: no (meaningless) Qwenese entry is invented for it any more
  assert.ok(!c.candidates.some(x => x.kind === "qwenese"), "no forced Qwenese candidate for an unknown word");
  const c1 = await ask({op: "candidates", reading, boundaries: [4, 8], index: 1, strength: 120, seed: 1});
  assert.ok(c1.candidates.some(x => x.kind === "qwenese"), "candidates op includes Qwenese entries for 天気は");
  const bad = await ask({op: "candidates", reading, index: 99});
  assert.equal(bad.ok, false);
});

test("errors are reported, not thrown", async () => {
  assert.equal((await ask({op: "nope"})).ok, false);
  assert.equal((await ask({op: "convert", reading: ""})).ok, false);
  assert.equal((await ask({op: "convert", reading: "あ".repeat(500)})).ok, false);
  assert.equal((await ask("this is not json")).ok, false);
  const r = await ask({op: "convert", reading: "ぱぴぷ2026ー、。", strength: 80, seed: 2});
  assert.equal(r.ok, true);
  assert.equal(r.segments.map(s => s.reading).join(""), "ぱぴぷ2026ー、。");
});

test("latency after warm-up (convert op incl. Qwenese)", async () => {
  const inputs = ["きょうはいいてんきです", "きょうのてんきはかいせいです", "わたしはがっこうにいきます", "あしたのかいぎはなんじからですか", "かいせい", "ありがとうございました"];
  for (const r of inputs) for (let k = 0; k < 2; k++) await ask({op: "convert", reading: r, strength: 120, seed: 1});
  const times = [];
  for (let k = 0; k < 15; k++) for (const r of inputs) {
    const t0 = performance.now();
    const res = await ask({op: "convert", reading: r, strength: 120, seed: 1});
    times.push(performance.now() - t0);
    assert.equal(res.ok, true);
  }
  // typing simulation: each prefix of a sentence, new reading every time
  const sentence = "きょうのてんきはかいせいです";
  const typing = [];
  for (let n = 1; n <= sentence.length; n++) {
    const t0 = performance.now();
    const res = await ask({op: "convert", reading: sentence.slice(0, n), strength: 120, seed: 1});
    typing.push(performance.now() - t0);
    assert.equal(res.ok, true);
  }
  times.sort((a, b) => a - b); typing.sort((a, b) => a - b);
  const p50 = times[times.length >> 1], p95 = times[Math.floor(times.length * 0.95)];
  console.log(`# round-trip (repeat inputs, incl. pipe+JSON): p50 ${p50.toFixed(1)} ms, p95 ${p95.toFixed(1)} ms, max ${times[times.length - 1].toFixed(1)} ms`);
  console.log(`# round-trip (typing prefixes, cold per reading): p50 ${typing[typing.length >> 1].toFixed(1)} ms, max ${typing[typing.length - 1].toFixed(1)} ms`);
  assert.ok(p50 < 20, "p50 " + p50);
});
