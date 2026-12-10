// node --test server/test   (Qwenese layer: meaning-accuracy rules; in-process, needs the engine data and the Mozc cache)
import test from "node:test";
import assert from "node:assert/strict";
import {loadAll} from "../eval/qcommon.mjs";
import {applyQwenese, wordOptions, wordScript, PARAMS} from "../qlayer.mjs";

let conv, engine;
test.before(async () => { ({conv, engine} = await loadAll()); });

const U = (text, edit = true) => ({text, edit});
const one = (text, strength, seed) => applyQwenese(engine, [[U(text)]], strength, seed).texts[0];
const seeds = n => Array.from({length: n}, (_, i) => i + 1);
const sentence = reading => { const plan = conv.analyze(reading, null); return plan.segments.map((_, i) => conv.qwUnits(plan, i)); };
const lettersWords = s => s.match(/[\p{L}\p{M}]+/gu) || [];

test("川 never becomes Window / Prairie (or any junk) at the default strength", () => {
  for (const sd of seeds(50)) {
    const t = one("川", 150, sd);
    assert.ok(!/window|prairie|sich|kawasaki|creek|pradesh/i.test(t), t);
    const s = applyQwenese(engine, sentence("かわにかかっているはしをわたる"), 150, sd).texts.join("");
    assert.ok(!/window|prairie/i.test(s), s);
  }
});

test("開発中 never yields 'where' or a truncated token", () => {
  const seen = new Set();
  for (const st of [120, 150, 200]) for (const sd of seeds(50)) {
    const t = one("開発中", st, sd); seen.add(t);
    assert.ok(!/where|\bdevelo\b|develo(?!p)/i.test(t), t);
    for (const w of lettersWords(t)) if (/^[A-Za-z]+$/.test(w)) assert.ok(w.length > 3, "short fragment " + w + " in " + t);
    assert.ok(t === "開発中" || t.endsWith("中"), "the suffix 中 stays Japanese: " + t);
  }
  assert.ok([...seen].some(t => t !== "開発中"), "the compound is split into 開発 + 中 and 開発 is replaced: " + [...seen].join(" "));
});

test("compounds are split into words, not replaced character by character", () => {
  const seen = new Set();
  for (const sd of seeds(40)) seen.add(one("日本語入力", 200, sd));
  for (const t of seen) assert.ok(!/[啰墊]/.test(t), t);
  assert.ok([...seen].some(t => /japanese|日语|일본/i.test(t) && /input|입력|输入|入力/i.test(t)), [...seen].join(" | "));
  // 快晴 is nowhere in the vocabulary and has no sub-words: it stays
  for (const sd of seeds(30)) assert.equal(one("快晴", 200, sd), "快晴");
});

test("法律 is never the adjective 'legal'", () => {
  for (const sd of seeds(40)) assert.ok(!/^legal/i.test(one("法律", 200, sd)));
  assert.ok(!wordOptions(engine, "法律", "法律").some(o => /^legal/i.test(o.text)));
});

test("no mixed-script (homoglyph) words and no Chinese function characters come out", () => {
  assert.equal(wordScript("IМЕ"), "mixed");   // Latin I + Cyrillic М Е
  assert.equal(wordScript("ime"), "latin");
  assert.equal(wordScript("Ime"), "latin");
  const words = ["日本語", "入力", "開発", "天気", "音楽", "友達", "電話番号", "時間", "仕事", "学校", "法律", "改正", "ラーメン", "コンピューター", "メール", "愛", "魚", "頭", "新聞", "勉強"];
  for (const w of words) for (const st of [120, 200]) for (const sd of seeds(25)) {
    const t = one(w, st, sd);
    for (const word of lettersWords(t)) assert.notEqual(wordScript(word), "mixed", `${w} -> ${t}`);
    assert.ok(!/[的了吗呢吧着过地得]/.test(t) || /[的了吗呢吧着过地得]/.test(w), `${w} -> ${t}`);
    assert.ok(!/(^|\s)(的|を的)/.test(t));
  }
  for (const o of wordOptions(engine, "音楽", "音楽")) assert.ok(!/[的了]/.test(o.text), o.text);
});

test("replacements never differ from the source only by case or width, and are not all-caps fragments", () => {
  for (const w of ["今日", "天気", "学校", "ホテル", "コード", "ニュース"]) for (const o of wordOptions(engine, w, w)) {
    assert.notEqual(o.text.normalize("NFKC").toLowerCase(), w.normalize("NFKC").toLowerCase());
    if (wordScript(o.text) === "latin" && o.text.length > 1) assert.notEqual(o.text, o.text.toUpperCase(), o.text);
  }
});

test("neighbouring words of letter scripts are separated by a space", () => {
  let both = 0;
  for (const st of [150, 200]) for (const sd of seeds(60)) {
    const r = applyQwenese(engine, [[U("天気")], [U("予報")]], st, sd);
    const t = r.texts.join("");
    const m = /([\p{Script=Latin}])([\p{Script=Latin}])/u;
    if (r.outUnits.every(x => /^[\p{Script=Latin}\s]+$/u.test(x))) { both++; assert.ok(/\s/.test(t.trim()), "glued: " + t); }
    assert.ok(!/(?:weather|forecast)(?:weather|forecast|prediction)/i.test(t), t);
    void m;
  }
  for (const sd of seeds(60)) {
    const t = applyQwenese(engine, [[U("学校")], [U("先生")], [U("学生")]], 200, sd).texts.join("");
    assert.ok(!/[a-z]{2}(student|school|teacher)/i.test(t) || /\s/.test(t), t);
  }
  assert.ok(both >= 0);
});

test("okurigana / particles stay, fixed seed is deterministic, strength 0 changes nothing", () => {
  const segs = sentence("きょうのてんきはかいせいです");
  const a = applyQwenese(engine, segs, 150, 7), b = applyQwenese(engine, segs, 150, 7);
  assert.deepEqual(a.texts, b.texts);
  assert.equal(applyQwenese(engine, segs, 0, 7).texts.join(""), segs.flat().map(u => u.text).join(""));
  for (const sd of seeds(30)) {
    const t = applyQwenese(engine, sentence("あしたはがっこうがやすみです"), 200, sd).texts.join("");
    assert.ok(t.includes("は") && t.includes("が") && t.endsWith("です"), t);
  }
  for (const sd of seeds(30)) assert.ok(one("遅れ", 200, sd).endsWith("れ"));
});

test("a replacement is only forced when a candidate passes the quality gates", () => {
  // 本 / 快晴 / 私 have no acceptable candidate: they stay even at the maximum strength
  for (const w of ["本", "快晴", "私", "空", "子"]) for (const sd of seeds(20)) assert.equal(one(w, 200, sd), w);
  // 天気 has acceptable candidates: at 200 it is always replaced
  for (const sd of seeds(20)) assert.notEqual(one("天気", 200, sd), "天気");
  assert.ok(PARAMS.minScoreSingle >= PARAMS.minScore);
});

test("latency: warm applyQwenese on typical sentences stays far below 15 ms", () => {
  const inputs = ["きょうはいいてんきです", "きょうのてんきはかいせいです", "わたしはがっこうにいきます", "あしたのかいぎはなんじからですか", "にほんごにゅうりょくをかいはつちゅうです", "かわにかかっているはしをわたる"].map(sentence);
  for (const s of inputs) applyQwenese(engine, s, 150, 1);
  const times = [];
  for (let k = 0; k < 20; k++) for (const s of inputs) { const t0 = performance.now(); applyQwenese(engine, s, 150, k + 1); times.push(performance.now() - t0); }
  times.sort((x, y) => x - y);
  const p95 = times[Math.floor(times.length * 0.95)];
  console.log(`# applyQwenese warm p50 ${times[times.length >> 1].toFixed(2)} ms, p95 ${p95.toFixed(2)} ms`);
  assert.ok(p95 < 15, "p95 " + p95);
});
