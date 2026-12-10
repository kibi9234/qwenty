// Combines the Mozc analysis with a Zenzai sentence: sanity checks, then alignment onto the lattice.
// plan.zenz tells what happened: "aligned" (exact lattice path), "same" (zenz == Mozc best), "approx"
// (character-aligned), or "rejected:<why>" / "mozc" (Mozc result kept).
// Zenz sometimes hallucinates on very short / odd input; these checks use the reading as ground truth.
export function sanity(reading, text) {
  // ASCII / full-width alphanumeric runs of the reading must survive verbatim and in order
  const toks = reading.match(/[0-9A-Za-z０-９Ａ-Ｚａ-ｚ]+/g) || [];
  let pos = 0;
  for (const t of toks) { const at = text.indexOf(t, pos); if (at < 0) return "alnum"; pos = at + t.length; }
  // no runaway repetition that is not in the reading
  const rep = /(.)\1{3,}/u.exec(text);
  if (rep && !reading.includes(rep[0])) return "repeat";
  if (/[-�]/.test(text)) return "private";
  if (text.length > reading.length * 3 + 12) return "long";
  return null;
}

export function applyZenz(conv, plan, reading, zenzText, cuts, segBest) {
  const mozcBest = plan.segments.map(segBest).join("");
  const keep = why => { plan.zenz = why; return plan; };
  if (!zenzText) return keep("mozc");
  const bad = sanity(reading, zenzText);
  if (bad) return keep("rejected:" + bad);
  if (zenzText === mozcBest) return keep("same");
  // Zenz left a short input as it was typed while the dictionary knows a conversion: trust the dictionary
  if (zenzText === reading && reading.length <= 8 && mozcBest !== reading) return keep("rejected:unconverted");
  const a = conv.alignPlan(plan, zenzText, cuts);
  if (a) return a;
  // no lattice path: character-aligned fallback, only for inputs long enough and close enough to the Mozc result
  const mt = [...mozcBest], zt = [...zenzText];
  if (reading.length >= 4 && lcsRatio(mt, zt) >= 0.6) {
    const ap = conv.approxPlan(plan, zenzText);
    if (ap) return ap;
  }
  return keep("rejected:unaligned");
}

function lcsRatio(a, b) {
  if (!a.length || !b.length) return 0;
  let prev = new Uint16Array(b.length + 1);
  for (let i = 1; i <= a.length; i++) {
    const cur = new Uint16Array(b.length + 1);
    for (let j = 1; j <= b.length; j++) cur[j] = a[i - 1] === b[j - 1] ? prev[j - 1] + 1 : Math.max(prev[j], cur[j - 1]);
    prev = cur;
  }
  return prev[b.length] / Math.max(a.length, b.length);
}
