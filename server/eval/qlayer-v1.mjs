// BASELINE COPY of the Qwenese layer before the meaning-accuracy work (used by qmeaning.mjs --layer=v1 for before/after numbers).
// Qwenese layer applied on top of the converted (kanji) segments.
//   - only the "head" (content word) of each segment goes to the engine; the attached function words
//     (particles, auxiliaries: は が を に です ます ...) are appended unchanged, so they can never be mangled;
//   - replacements containing Han characters outside Shift_JIS (JIS X 0208) are rejected (no tofu in legacy apps);
//   - if nothing was replaced although the input has a content word, retry with other seeds (then word candidates).
const SEP = ""; // survives engine.translate()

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

const isKanaOnly = s => /^[\u3041-\u309f\u30fc]+$/u.test(s);
const hasLetters = s => /[\p{Script=Han}\p{Script=Katakana}\p{Script=Latin}]/u.test(s);
const trailingHira = s => { const m = /[\u3041-\u309f\u30fc]+$/u.exec(s); return m && m[0] !== s ? m[0] : ""; };

/**
 * segs: per segment, an array of units {text, edit}. Only `edit` units (content words that contain Han / katakana /
 * latin letters) are given to the engine, one by one separated by a private-use mark; function words and kana-only
 * words are never sent, and a replacement must keep the unit's trailing okurigana. Returns
 * {texts: string[] (one per segment), replaced, nonJis}.
 * editor: {translate(text,{strength,seed}), candidates(word, ctx)}
 */
export function applyQwenese(editor, segs, strength, seed, opt = {}) {
  const units = segs.flat();
  const outU = units.map(u => u.text);
  const finish = (replaced, nonJis) => {
    let k = 0;
    // 記号の後ろ以外にある異体字セレクタ (U+FE00-FE0F) は見えない文字になるだけなので取り除く
    const clean = s => s.replace(/(?<!\p{S})[︀-️]/gu, "");
    return {texts: segs.map(s => clean(s.map(() => outU[k++]).join(""))), replaced, nonJis, outUnits: outU.slice()};
  };
  if (!editor || strength <= 0 || !units.length) return finish(0, 0);
  const eligible = units.map(u => !!u.edit && hasLetters(u.text) && !isKanaOnly(u.text));
  const anyEligible = eligible.some(Boolean);
  let replaced = 0, nonJis = 0;
  const done = new Array(units.length).fill(false);
  const okReplacement = (u, t) => { const hs = trailingHira(u.text); return !hs || t.endsWith(hs); };
  const tryOnce = (st, sd, allowNonJis) => {
    let r;
    try {
      const joined = units.map((u, i) => eligible[i] ? u.text : "").join(SEP);
      r = editor.translate(joined, {strength: st, seed: sd}).split(SEP);
    } catch { return 0; }
    if (r.length !== units.length) return 0;
    let c = 0;
    for (let i = 0; i < units.length; i++) {
      if (done[i] || !eligible[i]) continue;
      const t = r[i].trim();
      if (!t || t === units[i].text || !/\p{L}/u.test(t) || !okReplacement(units[i], t)) continue;
      const bad = nonJisHan(t);
      if (bad && !allowNonJis) continue;
      outU[i] = t; done[i] = true; c++;
      if (bad) nonJis++;
    }
    return c;
  };
  // 置き換える語数の下限: 強さに比例した割合 (120 → 6 割、150 → 7.5 割、200 → 全部) と minReplace の大きい方
  const eligibleCount = eligible.filter(Boolean).length;
  const ratio = opt.minRatio ?? Math.min(1, Math.max(0, strength / 200));
  const need = Math.min(eligibleCount, Math.max(opt.minReplace ?? 1, Math.ceil(eligibleCount * ratio)));
  const retries = opt.retries ?? 10;
  const plan = k => k === 0 ? [strength, seed] : [k <= 4 ? Math.max(strength, 150) : 200, (seed + k * 7919) >>> 0];
  // 1) replacements whose Han characters all exist in Shift_JIS
  for (let k = 0; k <= retries && (k === 0 || (replaced < need && anyEligible)); k++) { const [st, sd] = plan(k); replaced += tryOnce(st, sd, !!opt.allowNonJis); }
  // 2) the engine's best word candidate
  if (replaced < need && anyEligible) {
    const ctxText = units.map(u => u.text).join("");
    for (let i = 0; i < units.length && replaced < need; i++) {
      if (!eligible[i] || done[i]) continue;
      try {
        for (const c of editor.candidates(units[i].text, ctxText)) {
          if (c.target && c.target !== units[i].text && !nonJisHan(c.target) && okReplacement(units[i], c.target)) { outU[i] = c.target; done[i] = true; replaced++; break; }
        }
      } catch {}
    }
  }
  // 3) guarantee: accept characters outside Shift_JIS (shown through font fallback) unless forbidden
  if (replaced < need && anyEligible && !opt.strictJis)
    for (let k = 0; k <= retries && replaced < need; k++) { const [st, sd] = plan(k); replaced += tryOnce(st, sd, true); }
  return finish(replaced, nonJis);
}