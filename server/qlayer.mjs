// Qwenese layer applied on top of the converted (kanji) segments. Meaning accuracy comes first: a word is only replaced
// when the engine offers a candidate that passes the quality gates below; fewer replacements are better than wrong ones.
//
//   - only content words go to the engine (units with edit=true); particles / auxiliaries / hiragana stay Japanese;
//   - a unit is cut into script runs (Han / katakana / Latin / other). Hiragana runs (okurigana, particles) always stay;
//   - a Han run that is not in the engine vocabulary is split into vocabulary words (開発中 -> 開発 + 中,
//     日本語入力 -> 日本語 + 入力); suffix-like parts (中 的 性 化 ...) stay Japanese; there is NO blind character-by-character
//     replacement any more: single characters only change to a script variant of themselves (遅 -> 迟) with a high score;
//   - candidates come from the engine's ranked list (score = norm ratio * sign-bit correlation) and must pass
//       * a score threshold (stricter for single characters),
//       * a shape check: one script only (no Latin+Cyrillic homoglyph words), no kana, no all-caps / camelCase / code-like
//         glue words, no stop words, no truncated fragments ("DEVELO", "explan"), no Chinese function characters (的 了 ...),
//         no Korean case particles (-를 -는), no known Japanese/Chinese false friends (勉强, 手纸 ...),
//         no derived adjective / verb forms of a noun (legal for 法律),
//   - the replacement is drawn (seeded, weighted by score) among the candidates that pass; if none passes the word stays;
//   - the number of replaced words follows the strength (need = strength/200 of the eligible words) but never exceeds
//     the number of words that have an acceptable candidate;
//   - Latin / Hangul / Cyrillic ... words that become neighbours are separated by a space.
let jisHan = null;
export function isJisHan(ch) {
  if (!jisHan) {
    jisHan = new Set();
    const dec = new TextDecoder("shift_jis"), b = new Uint8Array(2);
    for (let lead = 0x81; lead <= 0xfc; lead++) {
      if (lead > 0x9f && lead < 0xe0) continue;
      b[0] = lead;
      for (let trail = 0x40; trail <= 0xfc; trail++) {
        b[1] = trail;
        const c = dec.decode(b);
        if (/^\p{Script=Han}$/u.test(c)) jisHan.add(c);
      }
    }
  }
  return jisHan.has(ch);
}
export const nonJisHan = s => { for (const ch of s) if (/\p{Script=Han}/u.test(ch) && !isJisHan(ch)) return true; return false; };

// Tunable parameters (see server/eval/qmeaning.mjs for the measurements behind the defaults).
export const PARAMS = {
  minScore: 0.38,          // multi-character words
  minScoreSingle: 0.42,    // one Han character as a word on its own
  minScoreKata: 0.38,      // katakana words
  minScoreVariant: 0.45,   // Han script variants of one character (遅 -> 迟)
  fragmentRatio: 0.85,     // a candidate is a fragment when a longer word starting with it scores >= ratio * its score
  baseRatio: 0.85,         // a derived form (-ing, -ed, -ly, -al ...) loses against its base word scoring >= ratio * its score
  preferJis: 0.6           // weight factor for candidates with Han characters outside Shift_JIS
};

// 意味の辞書 (server\lexicon.json): {語: [意味が合うと判定された置き換え...]}。
// server\eval\lexicon-build.mjs が意味判定 (server\eval\lexicon\labels-*.jsonl) から作る。
// 辞書にある語は、そこに載っている置き換えだけを使う (空なら置き換えない)。辞書にない語は従来どおり関門と閾値で選ぶ。
import {readFileSync as _readLex} from "node:fs";
let LEXICON = new Map();
try {
  const raw = JSON.parse(_readLex(new URL("./lexicon.json", import.meta.url), "utf8"));
  LEXICON = new Map(Object.entries(raw).map(([w, good]) => [w, new Set(good.map(g => g.normalize("NFKC").toLowerCase()))]));
} catch {}
export function setLexicon(map) { LEXICON = map; }  // テスト用
export const lexiconSize = () => LEXICON.size;
const LEX_PARAMS = {minScore: 0.33, minScoreSingle: 0.36, minScoreKata: 0.33, minScoreVariant: 0.4};

const hasLetters = s => /[\p{Script=Han}\p{Script=Katakana}\p{Script=Latin}]/u.test(s);
const isKanaOnly = s => /^[ぁ-ゟー]+$/u.test(s);
const HAN = /\p{Script=Han}/u;
const norm = s => s.normalize("NFKC").toLowerCase();

// Chinese function characters; a candidate containing one that the source does not contain is a phrase fragment ("的音乐").
const FUNC_HAN = /[的了吗呢吧着过地得和与在及等把被们就也很不个这那]/u;
// Suffix-like Han characters: the last part of a compound that stays Japanese when the rest is replaced.
const SUFFIX_HAN = new Set([..."中的性化用等者型式系員室会館場費料代量率度製産店課部署局党団派流論様君氏間内外鉄線"]);
const FUNC_KATA_HAN = /[上下用或进行开发做让使喝]/u;
// Japanese words whose "simplified" or Chinese form means something else.
const FALSE_FRIENDS = {
  "勉強": ["勉强"], "手紙": ["手纸"], "汽車": ["汽车"], "愛人": ["爱人"], "湯": ["汤"],
  "検討": ["检讨"], "経理": ["经理"], "老婆": ["老婆"],
  // same character, other sense (the engine ranks the wrong sense first)
  "空": ["empty"], "子": ["sub", "subs"], "私": ["private", "privately", "privat"], "父": ["parent", "parents"], "行": ["row", "rows"],
  "約束": ["constraint", "constraints", "contraint", "constrain", "约束"], "新聞": ["新闻", "news", "뉴스"], "病気": ["krank"],
  "日本語": ["한국어", "한글", "俄语", "德语", "法语", "汉语", "韩语", "西班牙语", "english", "简体中文"], "英語": ["法语", "德语", "日语", "俄语", "한국어"],
  "言葉": ["อะไร"], "机": ["machine", "machines", "machinery"], "日本": ["japanese"], "中国": ["chinese"], "韓国": ["korean", "koreans"],
  "正確": ["incorrect"], "フル": ["fullname", "fullfile"], "自身": ["own"], "指示": ["indicator", "indicators"], "効果": ["효과적인"], "申し訳": ["译"], "訳": ["译"]
};
const JUNK = new Set(["อะไร", "ˇ"]);
const STOP = new Set(("a an the and or of in on at to as by is it be that this where which what for from with s an are was were not but if do").split(" "));
const SHORT_OK = new Set(["tv", "pc", "ia", "mr", "yr", "id", "ok"]);
const DERIVED = /^(.{3,})(ingly|ically|ical|ally|ing|ed|ly|ive|ous|ic|al|ers?|ness|ment)$/;
const ADJ_NOUNSRC = /(ically|ical|ally|ic|ive|ous|ly)$/;
const AL_OK = new Set(["hospital", "animal", "capital", "festival", "journal", "material", "terminal", "signal", "portal", "arrival", "proposal", "approval", "survival", "rental", "metal", "petal", "meal", "goal", "deal", "total", "legal-"]);
const HANGUL_PARTICLE = /^(.{2,})(은|는|이|가|을|를|의|에|도|로|와|과|에서|으로|에게|까지|부터|처럼|보다|이다|입니다)$/u;

function scriptOf(ch) {
  if (/\p{Script=Latin}/u.test(ch)) return "latin";
  if (/\p{Script=Han}/u.test(ch)) return "han";
  if (/\p{Script=Hangul}/u.test(ch)) return "hangul";
  if (/\p{Script=Cyrillic}/u.test(ch)) return "cyrillic";
  if (/\p{Script=Greek}/u.test(ch)) return "greek";
  if (/\p{Script=Arabic}/u.test(ch)) return "arabic";
  if (/\p{Script=Hiragana}|\p{Script=Katakana}/u.test(ch)) return "kana";
  if (/\p{M}/u.test(ch)) return null;
  if (/\p{L}/u.test(ch)) return "other:" + (/\p{Script=Thai}/u.test(ch) ? "thai" : /\p{Script=Devanagari}/u.test(ch) ? "deva" : /\p{Script=Hebrew}/u.test(ch) ? "hebrew" : "x");
  return "none";
}
/** The single script of a word, or "mixed" / "none" ("IМЕ" with a Cyrillic М and Е is "mixed"). */
export function wordScript(w) {
  let s = null;
  for (const ch of w) {
    const k = scriptOf(ch);
    if (k === null) continue;
    if (k === "none") return "none";
    if (s === null) s = k; else if (s !== k) return "mixed";
  }
  return s ?? "none";
}
const wordy = ch => { const k = scriptOf(ch); return k && k !== "none" && k !== "han" && k !== "kana"; };
const lastChar = s => { const a = [...s]; return a[a.length - 1] || ""; };
const firstChar = s => { const a = [...s]; return a[0] || ""; };

function mulberry32(seed) {
  let a = seed >>> 0;
  return () => {
    a = (a + 0x6d2b79f5) >>> 0;
    let t = Math.imul(a ^ (a >>> 15), a | 1);
    t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

/** Cut a unit into runs: {type: han|kata|latin|hira|other, text}. */
export function scriptRuns(text) {
  const runs = [];
  const typeOf = ch => /\p{Script=Han}/u.test(ch) ? "han" : /[゠-ヿㇰ-ㇿｦ-ﾟ]/u.test(ch) ? "kata" : /[ぁ-ゟ]/u.test(ch) ? "hira"
    : /[A-Za-zÀ-ɏ]/u.test(ch) ? "latin" : "other";
  for (const ch of text) {
    const t = typeOf(ch), last = runs[runs.length - 1];
    if (last && last.type === t && t !== "other") last.text += ch; else runs.push({type: t, text: ch});
  }
  return runs;
}

// the candidate starts with the source's first character or one of its script variants (日本語 -> 日语, not 俄语)
function sameHead(editor, word, cand, ctx) {
  const a = [...word][0], b = [...cand][0];
  if (a === b) return true;
  try { return editor.hanCandidates(a, ctx, 6).some(c => c.target === b && c.score >= PARAMS.minScoreVariant); } catch { return false; }
}

/** Cheap vocabulary-aware helpers around one engine. */
function helpers(editor) {
  const memo = new Map();
  return {
    has: w => { let v = memo.get(w); if (v === undefined) { v = !!(editor.has && editor.has(w)); memo.set(w, v); } return v; }
  };
}

function isFragment(editor, source, cand, p) {
  if (!editor.extensions || [...cand.target].length < 3) return false;
  const lc = cand.target.toLowerCase();
  let ext;
  try { ext = editor.extensions(cand.target, source, 8, 6); } catch { return false; }
  for (const e of ext) {
    const suf = e.target.toLowerCase().slice(lc.length);
    if (/^(s|es|ed|d|ing|er|ers|ly|ies|'s|ness|ment|ments)$/.test(suf) || /^(은|는|이|가|을|를|의|에|도|로|와|과)$/u.test(suf)) continue;
    if (e.score >= p.fragmentRatio * cand.score) return true;
  }
  return false;
}

/**
 * Acceptable replacements of one word (best first): [{text, score, kind, nonJis}].
 *   kind: "word" (engine candidate) or "variant" (Han script variant of one character)
 *   opts: {single (one Han char), src (script of the source), params, ctx (context text), allowNonJis}
 */
export function wordOptions(editor, word, ctx = word, opts = {}) {
  const lex = opts.noLexicon ? undefined : LEXICON.get(word);
  if (lex) {
    // 意味の辞書にある語: 判定と同じ緩めの閾値で候補を出し、意味が合うと判定されたものだけ残す
    if (!lex.size) return [];
    const params = {...(opts.params || PARAMS), ...LEX_PARAMS};
    return wordOptions(editor, word, ctx, {...opts, params, noLexicon: true}).filter(o => lex.has(norm(o.text)));
  }
  let p = opts.params || PARAMS;
  // 意味の辞書が読み込まれていて、そこに無い語 (判定していない語) は閾値を上げて慎重に選ぶ
  if (!opts.noLexicon && LEXICON.size) p = {...p, minScore: Math.max(p.minScore, 0.45), minScoreKata: Math.max(p.minScoreKata, 0.45), minScoreSingle: Math.max(p.minScoreSingle, 0.5)};
  const src = norm(word);
  const srcHan = /^\p{Script=Han}+$/u.test(word);
  const srcLen = [...word].length;
  const srcKata = /^[゠-ヿ]+$/u.test(word);
  const srcAllCaps = word === word.toUpperCase() && word !== word.toLowerCase();
  let raw = [];
  try { raw = editor.candidates(word, ctx, 30); } catch { raw = []; }
  const variants = [];
  if (srcLen === 1 && srcHan && editor.hanCandidates) {
    try { for (const c of editor.hanCandidates(word, ctx, 4)) variants.push({...c, kind: "variant"}); } catch {}
  }
  const threshold = srcLen === 1 && srcHan ? p.minScoreSingle : srcKata ? p.minScoreKata : p.minScore;
  const ff = (FALSE_FRIENDS[word] || []).map(norm);
  const out = [];
  const consider = (c, kind) => {
    const t = c.target;
    if (!t || norm(t) === src) return;
    if (c.score < (kind === "variant" ? p.minScoreVariant : threshold)) return;
    const sc = wordScript(t);
    if (sc === "mixed" || sc === "none" || sc === "kana") return;           // homoglyph words, marks, kana
    if (ff.includes(norm(t)) || JUNK.has(t)) return;
    if (opts.verbal && srcLen === 1 && kind !== "variant") return;           // 行き -> "row": a lone stem character only changes script
    if (opts.variantOnly && kind !== "variant") return;
    if (sc === "han") {
      if (!srcHan && !srcKata && !/^\p{Script=Latin}+$/u.test(word)) return;
      if (srcHan && [...t].length !== srcLen) return;                        // a phrase, or a word that lost a character (渋谷 -> 涩)
      if (srcKata && (FUNC_KATA_HAN.test(t) || [...t].length > Math.max(2, Math.floor(srcLen / 2)))) return;
      if (srcHan && srcLen > 1 && kind !== "variant" && !sameHead(editor, word, t, ctx)) return; // 日本語 -> 俄语
      if (FUNC_HAN.test(t) && !FUNC_HAN.test(word)) return;
      if (kind !== "variant" && srcLen === 1 && [...t].length === 1 && c.score < p.minScoreVariant) return;
    } else {
      if (kind === "variant") return;
      if ([...t].length > Math.max(14, srcLen * 5)) return;
      if (sc === "hangul") { const m = HANGUL_PARTICLE.exec(t); if (m && editor.has && editor.has(m[1])) return; }
      if (sc === "latin") {
        const lt = t.toLowerCase();
        if (/[a-zß-ÿ][A-Z]/.test(t)) return;                      // camelCase identifiers
        if (t.length > 1 && t === t.toUpperCase() && !srcAllCaps) return;   // ALL CAPS fragments / acronyms
        if (t.length <= 2 && !SHORT_OK.has(lt)) return;
        if (STOP.has(lt)) return;
        if (/^(get|set)(?!ting|tle|up|back|away)[a-z]{3,}$/.test(lt)) return;
        if (!c.spaced) return;                                              // never seen as a word start: a continuation fragment
        if (!/^[a-zß-ɏ]+$/i.test(t)) return;
      }
    }
    if (isFragment(editor, word, c, p)) return;
    out.push({text: t, score: c.score, kind, nonJis: nonJisHan(t), rank: c.rank});
  };
  for (const c of raw) consider(c, "word");
  for (const c of variants) consider(c, "variant");
  // derived forms (legal for 法律, studying for 研究, reported for 報告) lose against a base word of similar score
  const byLower = new Map();
  for (const o of out) { const k = o.text.toLowerCase(); const b = byLower.get(k); if (!b || o.score > b.score) byLower.set(k, o); }
  let list = [...byLower.values()];
  if (opts.noun !== false) {
    list = list.filter(o => {
      const lt = o.text.toLowerCase();
      if (wordScript(o.text) !== "latin") return true;
      const nounSrc = !opts.verbal;
      if (nounSrc && ADJ_NOUNSRC.test(lt)) return false;
      if (nounSrc && /al$/.test(lt) && lt.length >= 5 && !AL_OK.has(lt)) return false;
      const m = DERIVED.exec(lt);
      if (m) {
        for (const b of [m[1], m[1] + "e", m[1].replace(/(.)\1$/, "$1"), m[1].replace(/i$/, "y")]) {
          const base = byLower.get(b);
          if (base && base.score >= p.baseRatio * o.score) return false;
        }
        if (nounSrc && /(ed|ly)$/.test(lt)) return false;
      }
      return true;
    });
  }
  // case: never shout; prefer the lower-case spelling of a word unless only a capitalised form exists
  for (const o of list) if (wordScript(o.text) === "latin" && /^[A-Z][a-z]/.test(o.text)) {
    const lower = o.text.toLowerCase();
    const l = out.find(x => x.text === lower);
    if (l) o.text = lower;
    else if (opts.lowerCase !== false && editor.has && editor.has(lower) && !/^(Tokyo|Osaka|Japan|China|Korea|America|Kyoto)$/.test(o.text)) o.text = lower;
  }
  list.sort((a, b) => b.score - a.score);
  if (opts.allowNonJis === false) list = list.filter(o => !o.nonJis);
  return list;
}

// words from the vocabulary inside a Han run: [{text, kind: "word" | "suffix" | "other"}]
function splitHan(editor, h, run) {
  const chars = [...run], n = chars.length;
  if (n < 2 || n > 12) return null;
  const best = new Array(n + 1).fill(Infinity), back = new Array(n + 1).fill(-1);
  best[0] = 0;
  for (let j = 1; j <= n; j++) {
    for (let i = 0; i < j; i++) {
      if (best[i] === Infinity) continue;
      const sub = chars.slice(i, j).join("");
      let cost;
      if (j - i === 1) cost = i > 0 && SUFFIX_HAN.has(sub) ? 0.5 : h.has(sub) ? 1.5 : 3;
      else if (h.has(sub)) cost = 1;
      else continue;
      if (best[i] + cost < best[j] - 1e-9) { best[j] = best[i] + cost; back[j] = i; }
    }
  }
  if (best[n] === Infinity) return null;
  const parts = [];
  for (let j = n; j > 0; j = back[j]) parts.unshift(chars.slice(back[j], j).join(""));
  return parts.length > 1 ? parts : null;
}

/** Katakana spelling variants that the vocabulary may know (コンピューター -> コンピュータ). */
function kataForms(w) {
  const out = [w];
  if (w.endsWith("ー") && w.length > 2) out.push(w.slice(0, -1));
  if (w.includes("ヴ")) out.push(w.replace(/ヴァ/g, "バ").replace(/ヴィ/g, "ビ").replace(/ヴ/g, "ブ"));
  return out;
}

/**
 * segs: per segment, an array of units {text, edit}. Only `edit` units (content words) are processed.
 * Returns {texts: string[] (one per segment), replaced (words), nonJis, trace: [{unit, src, out, score, kind}]}.
 * editor: engine with candidates(word, ctx, n), hanCandidates, has, extensions (see vendor/engine.js).
 * opt: {minReplace, allowNonJis, strictJis, minRatio, params}
 */
export function applyQwenese(editor, segs, strength, seed, opt = {}) {
  const units = segs.flat();
  const trace = [];
  const outU = units.map(u => u.text);
  const finish = (replaced, nonJis) => {
    // spaces between neighbouring words of letter scripts (Latin Latin, Latin Hangul ...) when one of them was replaced
    for (let i = 1; i < units.length; i++) {
      if ((outU[i] !== units[i].text || outU[i - 1] !== units[i - 1].text) && outU[i] && outU[i - 1] &&
          wordy(lastChar(outU[i - 1])) && wordy(firstChar(outU[i]))) outU[i] = " " + outU[i];
    }
    let k = 0;
    // 記号の後ろ以外にある異体字セレクタ (U+FE00-FE0F) は見えない文字になるだけなので取り除く
    const clean = s => s.replace(/(?<!\p{S})[︀-️]/gu, "");
    return {texts: segs.map(s => clean(s.map(() => outU[k++]).join(""))), replaced, nonJis, trace, outUnits: outU.slice()};
  };
  if (!editor || !(strength > 0) || !units.length) return finish(0, 0);
  const p = {...PARAMS, ...(opt.params || {})};
  const h = helpers(editor);
  const eligible = units.map(u => !!u.edit && hasLetters(u.text) && !isKanaOnly(u.text));
  const eligibleCount = eligible.filter(Boolean).length;
  if (!eligibleCount) return finish(0, 0);
  const ctx = units.map(u => u.text).join("");
  const rand = mulberry32((seed >>> 0) ^ 0x9e3779b9);

  // 1) pieces and their acceptable options, per unit
  const plans = units.map((u, i) => {
    if (!eligible[i]) return null;
    const pieces = [];   // {text, options|null}
    let any = false;
    const runs = scriptRuns(u.text);
    runs.forEach((r, ri) => {
      let options = null;
      const wo = (t, extra = {}) => wordOptions(editor, t, ctx, {allowNonJis: opt.allowNonJis !== false && !opt.strictJis, params: p, ...extra});
      if (r.type === "han") {
        const single = [...r.text].length === 1;
        const verbal = !!runs[ri + 1] && runs[ri + 1].type === "hira"; // 食べ, 遅れ, 大きな: a Han stem followed by okurigana
        options = wo(r.text, {verbal});
        // 意味の辞書に載っている語は、置き換えが無くても分割しない (共有 -> 共 + 有 -> 共计 を防ぐ)
        if (!options.length && !single && !h.has(r.text) && !LEXICON.has(r.text)) {
          const parts = splitHan(editor, h, r.text);
          if (parts) {
            const sub = parts.map((t, k) => {
              if (k > 0 && SUFFIX_HAN.has(t) && [...t].length === 1) return {text: t, options: null};
              const o = wo(t, {verbal: verbal && k === parts.length - 1, variantOnly: [...t].length === 1});
              return {text: t, options: o.length ? o : null};
            });
            // a compound whose only part that would change is a lone character is left alone
            if (sub.some(s => s.options && ([...s.text].length > 1 || s.options[0].kind === "variant"))) {
              for (const s of sub) { pieces.push(s); if (s.options) any = true; }
              return;
            }
          } else {
            // not a vocabulary word and no word split: each character may only become a script variant of itself
            const sub = [...r.text].map(c => {
              const o = wo(c, {verbal}).filter(x => x.kind === "variant");
              return {text: c, options: o.length ? o : null};
            });
            if (sub.some(s => s.options)) { for (const s of sub) { pieces.push(s); if (s.options) any = true; } return; }
          }
        }
      } else if (r.type === "kata") {
        for (const f of kataForms(r.text)) {
          if (f !== r.text && !h.has(f)) continue;
          options = wo(f);
          if (options.length) break;
        }
      } else if (r.type === "latin") {
        const t = r.text;
        const nameLike = t.length <= 3 || /[A-Z]/.test(t) || /\d/.test(u.text);
        if (!nameLike) options = wo(t.toLowerCase(), {lowerCase: false});
      }
      if (options && options.length) any = true; else options = null;
      pieces.push({text: r.text, options});
    });
    return any ? pieces : null;
  });

  // 2) choose which words change: the strength sets how many (need), words with a better candidate go first
  const cands = [];
  plans.forEach((pl, i) => {
    if (!pl) return;
    const best = Math.max(...pl.filter(x => x.options).map(x => x.options[0].score));
    // engine-style probability of leaving the word alone, from its best score
    const offset = -1.6 + Math.LN10 * (strength / 50);
    const lw = 11 * (best - 1) + offset, shift = Math.max(0, lw);
    const prob = Math.min(0.995, Math.max(0.02, 1 / (1 + Math.exp(-shift) / Math.exp(lw - shift))));
    cands.push({i, prob, key: Math.pow(rand(), 1 / Math.max(prob, 0.02))});
  });
  const ratio = opt.minRatio ?? Math.min(1, Math.max(0, strength / 200));
  const need = Math.min(cands.length, Math.max(opt.minReplace ?? 1, Math.ceil(eligibleCount * ratio)));
  cands.sort((a, b) => b.key - a.key);
  // words are taken in key order until `need` is reached; the ones whose own draw says "keep" come after the others
  const chosen = new Set(cands.slice(0, need).map(c => c.i));

  // 3) draw the replacements
  let replaced = 0, nonJis = 0;
  for (const i of chosen) {
    const pieces = plans[i];
    const texts = [], reps = [];
    let changed = false;
    for (const pc of pieces) {
      if (!pc.options) { texts.push(pc.text); reps.push(false); continue; }
      const opts = pc.options;
      const best = opts[0].score;
      const wts = opts.map(o => Math.exp(11 * (o.score - best)) * (o.nonJis ? p.preferJis : 1));
      let r = rand() * wts.reduce((a, b) => a + b, 0), k = 0;
      for (; k < opts.length - 1; k++) { r -= wts[k]; if (r < 0) break; }
      const o = opts[k];
      texts.push(o.text); reps.push(true); changed = true;
      if (o.nonJis) nonJis++;
      trace.push({unit: i, src: pc.text, out: o.text, score: +o.score.toFixed(3), kind: o.kind});
    }
    if (changed) {
      // the honorific prefix of a replaced word goes with it (お仕事 -> work, not おwork)
      if (texts.length > 1 && !reps[0] && /^[おご御]$/u.test(texts[0]) && reps[1]) { texts.shift(); reps.shift(); }
      let s = "";
      texts.forEach((t, k) => { if (s && (reps[k] || reps[k - 1]) && wordy(lastChar(s)) && wordy(firstChar(t))) s += " "; s += t; });
      outU[i] = s; replaced++;
    }
  }
  return finish(replaced, nonJis);
}
