// node --test server/test   (converter tests; builds the dictionary cache into a temp dir on first run)
import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import {fileURLToPath} from "node:url";
import {ensureCache, loadDict, Converter, classifyFeature, hiraToKata, kataToHira} from "../converter.mjs";

const here = path.dirname(fileURLToPath(import.meta.url));
const dictDir = path.join(here, "..", "mozc-dict");
const cacheFile = path.join(process.env.QWENTY_TEST_CACHE || path.join(os.tmpdir(), "qwenty-test-cache"), "mozc-dict.bin");

let conv;
test.before(async () => {
  const t0 = Date.now();
  const r = await ensureCache(dictDir, cacheFile);
  const t1 = Date.now();
  const dict = await loadDict(cacheFile);
  conv = new Converter(dict);
  console.log(`# cache ${r.built ? "built in " + (t1 - t0) + " ms" : "reused"}, loaded in ${Date.now() - t1} ms, ${(dict.bytes / 1048576).toFixed(1)} MiB, ${dict.E} entries`);
});

const best = plan => plan.segments.map(s => s.words.map(w => w.surf).join("")).join("");
const texts = (plan, i) => conv.segmentCandidates(plan, i).map(c => c.text);

test("kana helpers", () => {
  assert.equal(hiraToKata("きょうは"), "キョウハ");
  assert.equal(kataToHira("キョウハ"), "きょうは");
  assert.equal(hiraToKata("ー"), "ー");
});

test("POS classification", () => {
  assert.equal(classifyFeature("助詞,格助詞,一般,*,*,*,が"), 1);
  assert.equal(classifyFeature("助動詞,*,*,*,特殊・デス,基本形,です"), 1);
  assert.equal(classifyFeature("名詞,一般,*,*,*,*,*"), 0);
  assert.equal(classifyFeature("名詞,接尾,一般,*,*,*,*"), 1);
  assert.equal(classifyFeature("動詞,非自立,*,*,*,*,*"), 1);
  assert.equal(classifyFeature("接頭詞,名詞接続,*,*,*,*,*"), 2);
  assert.equal(classifyFeature("動詞,自立,*,*,サ変・スル,連用形,する"), 1);
  assert.equal(classifyFeature("動詞,自立,*,*,五段・カ行イ音便,連用形,書く"), 0);
  assert.equal(classifyFeature("記号,句点,*,*,*,*,*"), 1);
  assert.equal(classifyFeature("記号,括弧開,*,*,*,*,*"), 2);
});

test("かいせい candidates include 快晴, 改正, 回生, 改姓", () => {
  const plan = conv.analyze("かいせい", null);
  assert.equal(plan.segments.length, 1);
  const c = texts(plan, 0);
  for (const w of ["快晴", "改正", "回生", "改姓"]) assert.ok(c.includes(w), `${w} missing in ${c.join(" ")}`);
  assert.ok(c.includes("かいせい") && c.includes("カイセイ"), "kana forms present");
  assert.ok(c.length <= 32 && new Set(c).size === c.length, "deduped and capped");
  assert.equal(c[0], best(plan), "first candidate is the Viterbi best");
});

test("きょうはいいてんきです best path", () => {
  const plan = conv.analyze("きょうはいいてんきです", null);
  assert.equal(best(plan), "今日はいい天気です");
});

test("sentence segmentation (MS-IME-like bunsetsu)", () => {
  const plan = conv.analyze("きょうのてんきはかいせいです", null);
  const readings = plan.segments.map(s => s.reading);
  assert.equal(readings.join(""), "きょうのてんきはかいせいです");
  assert.ok(plan.segments.length >= 2 && plan.segments.length <= 3, readings.join("|"));
  const last = plan.segments[plan.segments.length - 1];
  assert.equal(last.reading, "かいせいです");
  assert.ok(best(plan).startsWith("今日の天気は"), best(plan));
  assert.ok(texts(plan, plan.segments.length - 1).includes("快晴です"), "快晴です among last-segment candidates");
  // particles / auxiliaries are attached to the preceding word, never start a segment
  for (const s of plan.segments.slice(1)) assert.ok(!/^[はがをにのでと]/.test(s.reading) || s.reading.startsWith("では"), s.reading);
  const p2 = conv.analyze("わたしはがっこうにいきます", null);
  assert.deepEqual(p2.segments.map(s => s.words.map(w => w.surf).join("")), ["私は", "学校に", "行きます"]);
  const p3 = conv.analyze("たべました", null);
  assert.deepEqual(p3.segments.map(s => s.words.map(w => w.surf).join("")), ["食べました"]);
});

test("explicit boundaries are respected", () => {
  const r = "きょうのてんきはかいせいです";
  const plan = conv.analyze(r, [4, 8]);
  assert.deepEqual(plan.segments.map(s => s.reading), ["きょうの", "てんきは", "かいせいです"]);
  assert.deepEqual(plan.cuts, [4, 8]);
  assert.equal(plan.segments.map(s => s.words.map(w => w.surf).join("")).join("")[0], "今");
  assert.ok(texts(plan, 2).includes("快晴です"));
  assert.ok(texts(plan, 1)[0].startsWith("天気"));
  // contiguous, in order, no gaps
  let pos = 0;
  for (const s of plan.segments) { assert.equal(s.s, pos); pos = s.e; }
  assert.equal(pos, r.length);
  // a boundary in the middle of a dictionary word forces a split of that word
  const p2 = conv.analyze("かいせい", [2]);
  assert.deepEqual(p2.segments.map(s => s.reading), ["かい", "せい"]);
  // out-of-range / duplicate boundaries are ignored
  const p3 = conv.analyze("かいせい", [0, 4, 9, -1, 2, 2]);
  assert.deepEqual(p3.cuts, [2]);
  // resize like Shift+Right on the first segment: [4,8] -> [5,8]
  const p4 = conv.analyze(r, [5, 8]);
  assert.deepEqual(p4.segments.map(s => s.reading), ["きょうのて", "んきは", "かいせいです"]);
});

test("unknown words, digits, punctuation never throw and always cover the reading", () => {
  for (const r of ["ぱぴぷぺぽ", "2026ねん", "コンピュータをかう", "てすと、てすと。", "「あ」", "abc123", "ー", "ゔぁいおりん", "ひらがなだけのへんなぶんしょうxyz"]) {
    const plan = conv.analyze(r, null);
    assert.equal(plan.segments.map(s => s.reading).join(""), r, r);
    for (let i = 0; i < plan.segments.length; i++) assert.ok(conv.segmentCandidates(plan, i).length >= 1);
  }
  const p = conv.analyze("2026ねん", null);
  assert.ok(best(p).startsWith("2026"));
  const q = conv.analyze("てすと、てすと。", null);
  assert.ok(q.segments.length >= 2);
  assert.ok(q.segments.some(s => s.reading.endsWith("、")), "読点 attaches to the preceding word");
});

test("dictionary prefix walk finds exact readings", () => {
  const d = conv.d;
  let checked = 0;
  for (let r = 0; r < d.R; r += 997) {
    const rd = String.fromCharCode(...d.readChars.subarray(d.readOff[r], d.readOff[r + 1]));
    const hit = d.exact(rd);
    assert.ok(hit && hit[0] === d.entStart[r] && hit[1] === d.entStart[r + 1], rd);
    checked++;
  }
  assert.ok(checked > 500);
  assert.equal(d.exact("ぬぬぬぬぬぬぬぬ"), null);
});

test("latency: analyze + candidates for typical input", () => {
  const inputs = ["きょうはいいてんきです", "きょうのてんきはかいせいです", "わたしはがっこうにいきます", "あしたのかいぎはなんじからですか",
                  "にほんごにゅうりょくのへんかんをかいはつしています", "かいせい", "ありがとうございました"];
  for (const r of inputs) { const p = conv.analyze(r, null); for (let i = 0; i < p.segments.length; i++) conv.segmentCandidates(p, i); } // warm up
  const times = [];
  for (let k = 0; k < 20; k++) for (const r of inputs) {
    const t0 = performance.now();
    const p = conv.analyze(r, null);
    for (let i = 0; i < p.segments.length; i++) conv.segmentCandidates(p, i);
    times.push(performance.now() - t0);
  }
  times.sort((a, b) => a - b);
  const p50 = times[times.length >> 1], p95 = times[Math.floor(times.length * 0.95)], max = times[times.length - 1];
  console.log(`# analyze+candidates: p50 ${p50.toFixed(2)} ms, p95 ${p95.toFixed(2)} ms, max ${max.toFixed(2)} ms (n=${times.length})`);
  assert.ok(p95 < 10, "p95 " + p95);
});
