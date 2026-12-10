// Modified by Qwenty (Apache-2.0 section 4(b) notice). This file differs from upstream in these ways:
//  1. load() now also exposes a word-level `candidates(word, contextText, wanted)` method (the engine's internal
//     makeEditor() candidates() function, previously not reachable from outside). Its entries also carry the BPE rank and
//     whether a word-start token exists (read-only information about the vocabulary). Added helpers: hanCandidates(ch)
//     (Han-only variants of one character), has(word) and extensions(prefix, sourceWord) (longer vocabulary words that
//     start with a prefix, scored with the engine's formula). ranked() takes an optional list length.
//  2. setProfile() memoizes the per-script-profile tables (last 16 profiles) instead of rebuilding them on every
//     profile change. This is pure caching; results are identical.
//  3. replacementFor() skips targets that contain no letter (marks only, such as U+FE0E), which would make the
//     original word disappear visually.
// Every changed line is marked "Modified by Qwenty". No other behaviour was changed.
// Adapted from the official Qwen4 tokenizer (Copyright 2026 Alibaba Cloud).
// JavaScript adaptation expands the contraction group into ASCII case pairs. See NOTICE.
// Protocol delimiters in user text stay ordinary text.
const pieces = /'(?:[sStdDmM]|[rR][eE]|[vV][eE]|[lL][lL])|[^\r\n\p{L}\p{N}]?[\p{L}\p{M}]+|\p{N}| ?[^\s\p{L}\p{M}\p{N}]+[\r\n]*|\s*[\r\n]+|\s+(?!\S)|\s+/gu;
const encoder = new TextEncoder();
const decoder = new TextDecoder("utf-8", {fatal: true, ignoreBOM: true});
// wordForm を変えるときは、下の符号行の条件と tools/pack.py の条件も見直す。
const wordForm = /^ ?[\p{L}\p{M}]+$/u;
// 長音符や結合濁点も、かなの文字種に含める。
const kana = /\p{Script_Extensions=Hiragana}|\p{Script_Extensions=Katakana}/u;
const families = [kana, /\p{Script=Han}/u, /\p{Script=Latin}/u, /\p{Script=Cyrillic}/u, /\p{Script=Hangul}/u, /\p{Script=Arabic}/u, /\p{Script=Devanagari}/u];
// Matched backtick spans and contiguous printable ASCII (excluding backticks).
const textRuns = /(?<ticks>`+)(?!`)[\s\S]*?(?<!`)\k<ticks>(?!`)|`{3,}[\s\S]*$|[\x21-\x5f\x61-\x7e]+/gu;
const joinedASCII = /\d|[^A-Za-z0-9][A-Za-z0-9]/u;
const latinStart = /^\p{Script=Latin}/u, latinEnd = /\p{Script=Latin}$/u;

function* editUnits(text, segmenter) {
  let offset = 0;
  for (const match of text.matchAll(textRuns)) {
    const unit = match[0];
    if (!unit.startsWith("`") && !joinedASCII.test(unit)) continue;
    yield* segmenter.segment(text.slice(offset, match.index));
    // These units retain their punctuation; the candidate vocabulary contains only words.
    yield {segment: unit, isWordLike: false, protected: true};
    offset = match.index + unit.length;
  }
  yield* segmenter.segment(text.slice(offset));
}

function editableText(units) {
  return units.filter(unit => !unit.protected).map(unit => unit.segment).join(" ");
}

// tools/distance.py で生成し、単体 HTML でも同じ命令列を使う。
const distanceCode = "AGFzbQEAAAABCAFgBH9/f38AAg8BA2VudgZtZW1vcnkCAAEDAgEABwgBBHNjYW4AAArdAwHaAwEDfyAAIAFqIQQCQANAIAIgA08NASACKAIAQQd0IQUgBSABaiEGIAJCACAAKQMAIAUpAwCFe3wgBCkDACAGKQMAhXt8IAApAwggBSkDCIV7fCAEKQMIIAYpAwiFe3wgACkDECAFKQMQhXt8IAQpAxAgBikDEIV7fCAAKQMYIAUpAxiFe3wgBCkDGCAGKQMYhXt8IAApAyAgBSkDIIV7fCAEKQMgIAYpAyCFe3wgACkDKCAFKQMohXt8IAQpAyggBikDKIV7fCAAKQMwIAUpAzCFe3wgBCkDMCAGKQMwhXt8IAApAzggBSkDOIV7fCAEKQM4IAYpAziFe3wgACkDQCAFKQNAhXt8IAQpA0AgBikDQIV7fCAAKQNIIAUpA0iFe3wgBCkDSCAGKQNIhXt8IAApA1AgBSkDUIV7fCAEKQNQIAYpA1CFe3wgACkDWCAFKQNYhXt8IAQpA1ggBikDWIV7fCAAKQNgIAUpA2CFe3wgBCkDYCAGKQNghXt8IAApA2ggBSkDaIV7fCAEKQNoIAYpA2iFe3wgACkDcCAFKQNwhXt8IAQpA3AgBikDcIV7fCAAKQN4IAUpA3iFe3wgBCkDeCAGKQN4hXt8pzYCACACQQRqIQIMAAsLCw==";
const batchSize = 512;

export function makeDistanceTables(rows, bitsPerTable) {
  if (bitsPerTable !== 1024) throw Error("符号表の行長が一致しません");
  const rowBytes = bitsPerTable / 8, tableBytes = rows * rowBytes;
  const offset = tableBytes * 2;
  const pages = Math.ceil((offset + batchSize * 4) / 65536);
  const memory = new WebAssembly.Memory({initial: pages, maximum: pages});
  const binary = Uint8Array.from(atob(distanceCode), c => c.charCodeAt(0));
  const {scan} = new WebAssembly.Instance(new WebAssembly.Module(binary), {env: {memory}}).exports;
  return {
    input: new Uint8Array(memory.buffer, 0, tableBytes),
    output: new Uint8Array(memory.buffer, tableBytes, tableBytes),
    batch: new DataView(memory.buffer, offset, batchSize * 4),
    measure(source, count) { scan(source * rowBytes, tableBytes, offset, offset + count * 4); }
  };
}

function script(s) {
  return families.findIndex(re => re.test(s));
}

function byteKey(s) {
  return Array.from(encoder.encode(s), b => String.fromCharCode(b)).join("");
}

export function readVocab(buffer, rows, tableRows) {
  const bytes = new Uint8Array(buffer), rowMap = new Int32Array(rows).fill(-1);
  const ranks = new Map(), words = new Array(rows), ids = [];
  const hanIds = new Set();
  const counts = Array.from({length: families.length + 1}, () => ({spaced: 0, plain: 0}));
  const plainFamily = new Int8Array(rows).fill(-1);
  let offset = 0, kept = 0;
  for (let id = 0; id < rows; id++) {
    const length = bytes[offset++];
    if (!length || offset + length > bytes.length) throw Error("語彙ファイルが不正です");
    const token = bytes.subarray(offset, offset + length);
    offset += length;
    const raw = String.fromCharCode(...token);
    if (ranks.has(raw)) throw Error("語彙ファイルが不正です");
    ranks.set(raw, id);
    let s;
    try { s = decoder.decode(token); } catch { continue; }
    if (/^ {0,2}[A-Za-z\x80-\xff]+$/.test(raw)) rowMap[id] = kept++;
    if (!wordForm.test(s) || s.length > 32) continue;
    words[id] = s.trimStart();
    if (rowMap[id] < 0) continue;
    ids.push(id);
    const family = script(words[id]) + 1;
    if (s.startsWith(" ")) counts[family].spaced++;
    else {
      counts[family].plain++;
      plainFamily[id] = family;
    }
    if (/^\p{Script=Han}$/u.test(words[id])) hanIds.add(id);
  }
  if (offset !== bytes.length || kept !== tableRows) throw Error("語彙と符号表の行数が一致しません");
  const candidateIds = ids.filter(id => {
    const family = plainFamily[id];
    if (family < 0) return true; // 空白付き ID はすべて残す。
    const {plain, spaced} = counts[family];
    if (plain >= spaced) return true;
    const spacedId = ranks.get(" " + byteKey(words[id]));
    return words[spacedId] !== undefined && rowMap[spacedId] >= 0;
  });
  return {ranks, words, ids: Uint32Array.from(candidateIds), hanIds, rowMap};
}

function* rawTokens(s, ranks) {
  for (const [piece] of s.matchAll(pieces)) {
    const raw = byteKey(piece);
    if (ranks.has(raw)) { yield raw; continue; }
    const tokens = [...raw];
    while (tokens.length > 1) {
      let best = Infinity, at = -1;
      for (let i = 0; i + 1 < tokens.length; i++) {
        const rank = ranks.get(tokens[i] + tokens[i + 1]);
        if (rank < best) { best = rank; at = i; }
      }
      if (at < 0) break;
      tokens.splice(at, 2, tokens[at] + tokens[at + 1]);
    }
    yield* tokens;
  }
}

export function tokenize(s, ranks) {
  return Array.from(rawTokens(s, ranks), token => ranks.get(token));
}

function hanCodecs() {
  const sets = [
    ["shift_jis", 0x81, 0xfc, 0x40, 0xfc],
    ["big5", 0xa4, 0xf9, 0x40, 0xfe],
    ["gb2312", 0xb0, 0xf7, 0xa1, 0xfe]
  ];
  const masks = new Map(), bytes = new Uint8Array(2);
  sets.forEach(([label, first, last, low, high], index) => {
    const codec = new TextDecoder(label);
    for (let lead = first; lead <= last; lead++) {
      if (index === 0 && lead > 0x9f && lead < 0xe0) continue;
      bytes[0] = lead;
      for (let trail = low; trail <= high; trail++) {
        bytes[1] = trail;
        const ch = codec.decode(bytes);
        if (/^\p{Script=Han}$/u.test(ch)) masks.set(ch, (masks.get(ch) || 0) | (1 << index));
      }
    }
  });
  return masks;
}

// Latin always stays eligible. Unlisted letter/mark scripts share the existing "other" family.
function familyBit(ch) {
  return 1 << (script(ch) + 1);
}

export function makeEditor(vocab, tables, norms) {
  const {ids, ranks, words, hanIds, rowMap} = vocab;
  const codecs = hanCodecs();
  const normalized = words.map(word => word.normalize("NFKC").toLowerCase());
  // 距離は 2 枚の 1024 ビットの不一致数の和なので、取り得る値は 2049 通り。
  const correlation = Float64Array.from({length: 2049}, (_, distance) =>
    Math.sin(Math.PI * (1 - distance / 1024) / 2));
  let cache = new Map();
  const profiles = new Map(); // Modified by Qwenty: remember the last 16 script profiles (pure memoization, same results)
  let profileKey, allowed, allowedHan;

  function setProfile(text) {
    const hits = [0, 0, 0];
    let scripts = 0, hasHan = false;
    for (const ch of text) {
      if (families[1].test(ch)) {
        hasHan = true;
        const mask = codecs.get(ch) || 0;
        for (let i = 0; i < hits.length; i++) if (mask & (1 << i)) hits[i]++;
      } else if (!families[2].test(ch) && /[\p{L}\p{M}]/u.test(ch)) scripts |= familyBit(ch);
    }
    const best = Math.max(...hits);
    const encodings = hasHan ? hits.reduce((mask, n, i) => n === best ? mask | (1 << i) : mask, 0) : 0;
    const key = scripts + "/" + encodings;
    if (key === profileKey) return;
    profileKey = key;
    const known = profiles.get(key); // Modified by Qwenty
    if (known) { cache = known.cache; allowed = known.allowed; allowedHan = known.allowedHan; return; }
    cache = new Map();
    allowed = ids.filter(id => {
      for (const ch of words[id]) {
        if (families[1].test(ch) ? !(codecs.get(ch) & encodings) : !(familyBit(ch) & scripts)) return true;
      }
      return false;
    });
    allowedHan = allowed.filter(id => hanIds.has(id));
    profiles.set(key, {cache, allowed, allowedHan}); // Modified by Qwenty
    if (profiles.size > 16) profiles.delete(profiles.keys().next().value);
  }

  function ranked(source, word, singleHan, wanted) { // Modified by Qwenty: optional `wanted` list length (default: 1 for single Han, 20 otherwise)
    const limit = wanted || (singleHan ? 1 : 20); // Modified by Qwenty
    const key = (singleHan ? ~source : source) + (wanted ? "/" + wanted : ""); // Modified by Qwenty
    if (cache.has(key)) return cache.get(key);
    const original = word.normalize("NFKC").toLowerCase(), sourceRow = rowMap[source];
    const best = [], pool = singleHan ? allowedHan : allowed;
    for (let first = 0; first < pool.length; first += batchSize) {
      const count = Math.min(batchSize, pool.length - first);
      for (let i = 0; i < count; i++) {
        const id = pool[first + i];
        tables.batch.setUint32(i * 4, rowMap[id], true);
      }
      tables.measure(sourceRow, count);
      for (let i = 0; i < count; i++) {
        const id = pool[first + i];
        const distance = tables.batch.getUint32(i * 4, true);
        const score = norms[rowMap[id]] * correlation[distance] / norms[sourceRow];
        if (best.length === limit && score <= best[limit - 1].score) continue;
        if (normalized[id].includes(original) || original.includes(normalized[id])) continue;
        let at = best.length;
        while (at && score > best[at - 1].score) at--;
        best.splice(at, 0, {id, score});
        if (best.length > limit) best.pop();
      }
    }
    cache.set(key, best);
    return best;
  }

  function sourceId(word) {
    const raw = byteKey(word);
    const id = Math.min(ranks.get(raw) ?? Infinity, ranks.get(" " + raw) ?? Infinity);
    return rowMap[id] >= 0 ? id : undefined;
  }

  // Modified by Qwenty: candidate objects also carry `spaced` (the candidate also exists as a word-start token " word") and
  // `rank` (BPE id; low = frequent). `wanted` lengthens the list (default 20, single Han chars 1).
  function describe(source, id, score) {
    const target = words[id];
    return {id, score, target, rank: id, spaced: ranks.has(" " + byteKey(target))};
  }

  // Modified by Qwenty: vocabulary words that START WITH `prefix` (longer by 1..maxExtra letters), scored against the source
  // word with the engine's own formula, best first. Used to tell word fragments ("explan") from words ("explanation").
  let lowerIndex = null;
  function extensions(prefix, sourceWord, maxExtra = 8, limit = 6) {
    const source = sourceId(sourceWord);
    if (source === undefined) return [];
    if (!lowerIndex) {
      lowerIndex = Array.from(ids, id => ({key: words[id].toLowerCase(), id})).sort((a, b) => a.key < b.key ? -1 : a.key > b.key ? 1 : 0);
    }
    const key = prefix.toLowerCase();
    let lo = 0, hi = lowerIndex.length;
    while (lo < hi) { const mid = (lo + hi) >> 1; if (lowerIndex[mid].key < key) lo = mid + 1; else hi = mid; }
    const rows = [], found = [], seen = new Set();
    for (let i = lo; i < lowerIndex.length && found.length < batchSize; i++) {
      const {key: k, id} = lowerIndex[i];
      if (!k.startsWith(key)) break;
      if (k.length === key.length || k.length > key.length + maxExtra || seen.has(k)) continue;
      seen.add(k); found.push({id, target: words[id]});
    }
    if (!found.length) return [];
    for (let i = 0; i < found.length; i++) tables.batch.setUint32(i * 4, rowMap[found[i].id], true);
    tables.measure(rowMap[source], found.length);
    for (let i = 0; i < found.length; i++) {
      const row = rowMap[found[i].id];
      found[i].score = norms[row] * correlation[tables.batch.getUint32(i * 4, true)] / norms[rowMap[source]];
    }
    return found.sort((a, b) => b.score - a.score).slice(0, limit);
  }

  function candidates(word, text = word, wanted) {
    setProfile(editableText([...editUnits(text, segmenter)]));
    const source = sourceId(word);
    if (source === undefined) return [];
    return ranked(source, word, false, wanted).map(({id, score}) => describe(source, id, score));
  }

  // Modified by Qwenty: Han-only candidates for ONE Han character (script variants such as 遅 -> 迟), best first.
  function hanCandidates(ch, text = ch, wanted = 6) {
    setProfile(editableText([...editUnits(text, segmenter)]));
    const source = sourceId(ch);
    if (source === undefined) return [];
    return ranked(source, ch, true, wanted).map(({id, score}) => describe(source, id, score));
  }

  // Modified by Qwenty: is `word` a token of the engine vocabulary?
  function inVocab(word) { return sourceId(word) !== undefined; }

  function draw(options, strength, previous, random) {
    if (!options.length) return;
    const offset = -1.6 + Math.LN10 * (strength / 50) + (previous ? Math.log(4.37) : 0);
    const logWeight = score => 11 * (score - 1) + offset;
    const shift = Math.max(0, logWeight(options[0].score));
    const stay = Math.exp(-shift);
    const weights = options.map(({score}) => Math.exp(logWeight(score) - shift));
    let pick = random() * weights.reduce((sum, weight) => sum + weight, stay) - stay;
    for (let i = 0; pick >= 0 && i < options.length; i++) {
      pick -= weights[i];
      if (pick < 0) return options[i].id;
    }
  }

  function replacementFor(word, strength, previous, random) {
    const source = sourceId(word);
    if (source !== undefined) {
      const id = draw(ranked(source, word, false), strength, previous, random);
      if (id === undefined) return;
      const target = words[id];
      if (!/\p{L}/u.test(target)) return; // Modified by Qwenty: never replace a word with marks only (e.g. U+FE0E), which renders as nothing
      return {target, spaced: ranks.get(" " + byteKey(target)) === id};
    }
    const target = word.replace(/\p{Script=Han}/gu, ch => {
      const id = sourceId(ch);
      if (id === undefined) return ch;
      const chosen = draw(ranked(id, ch, true), strength, previous, random);
      return words[chosen] ?? ch;
    });
    if (target !== word) return {target, spaced: false};
  }

  const segmenter = new Intl.Segmenter("ja", {granularity: "word"});
  function convert(text, strength, random = Math.random) {
    if (!strength) return text;
    const units = [...editUnits(text, segmenter)];
    setProfile(editableText(units));
    let previous = false;
    const choices = new Map();
    let result = "";
    let offset = 0, previousSpaced = false;
    let previousSegment = "", previousTarget = "";
    for (const {segment, isWordLike, protected: isProtected} of units) {
      if (isProtected || /[\r\n\u0085\u2028\u2029]/u.test(segment)) previous = false;
      let replacement;
      if (isWordLike && segment.length <= 40 && wordForm.test(segment) &&
          (segment.length !== 1 || /\p{Script=Han}/u.test(segment))) {
        replacement = replacementFor(segment, strength, previous, random);
        if (replacement) {
          if (!choices.has(segment)) choices.set(segment, replacement);
          replacement = choices.get(segment);
        }
        previous = !!replacement;
      }
      const target = replacement?.target ?? segment;
      const joinsLatin = latinStart.test(target) && latinEnd.test(previousTarget);
      const alreadyJoined = joinsLatin && latinStart.test(segment) && latinEnd.test(previousSegment);
      const needsSpace = replacement?.spaced && result.length > 0 && !/\s$/u.test(result);
      if ((needsSpace || joinsLatin) && !alreadyJoined) result += " ";
      if (!replacement && previousSpaced && isWordLike && /^[\p{L}\p{M}]/u.test(segment) && !latinStart.test(segment)) {
        // BPE の先頭トークンは Segmenter の語境界をまたぐことがある。
        const first = rawTokens(text.slice(offset), ranks).next().value;
        if (ranks.has(" " + first)) result += " ";
      }
      result += target;
      previousSegment = segment;
      previousTarget = target;
      previousSpaced = !!replacement?.spaced;
      offset += segment.length;
    }
    return result;
  }
  return {convert, candidates, hanCandidates, inVocab, extensions}; // Modified by Qwenty
}

function validateManifest(meta) {
  if (meta?.format !== "sign bits of even BF16 dimensions, little bit order" ||
      meta.vocabFormat !== "gzip of uint8 length + token bytes in rank order" ||
      meta.bitsPerTable !== 1024 ||
      !Number.isInteger(meta.rows) || meta.rows < 1 || meta.rows > 248320 ||
      !Number.isInteger(meta.tableRows) || meta.tableRows < 1 || meta.tableRows > meta.rows) {
    throw Error("Invalid manifest.json data format or geometry");
  }

  function checkPart(part, stem, suffix) {
    if (typeof part?.sha256 !== "string" || !/^[a-f0-9]{64}$/.test(part.sha256) ||
        part.file !== stem + "-" + part.sha256.slice(0, 12) + "." + suffix ||
        !Number.isSafeInteger(part.bytes) || part.bytes <= 0) {
      throw Error("Invalid manifest.json part: " + stem);
    }
  }

  checkPart(meta.vocab, "vocab", "gz");
  checkPart(meta.norms, "output-norm", "gz");
  const {lo, hi} = meta.norms;
  if (!Number.isFinite(lo) || !Number.isFinite(hi) || lo <= 0 || hi < lo ||
      !Number.isFinite((hi - lo) * 255)) {
    throw Error("Invalid manifest.json norm range");
  }

  const rowBytes = meta.bitsPerTable / 8;
  for (const name of ["input", "output"]) {
    const parts = meta.tables?.[name];
    if (!Array.isArray(parts)) throw Error("Missing manifest.json table: " + name);
    let rows = 0;
    for (const part of parts) {
      checkPart(part, name + "-" + rows, "bin");
      rows += part.bytes / rowBytes;
      if (!Number.isInteger(rows) || rows > meta.tableRows) {
        throw Error("Invalid manifest.json table part size: " + name);
      }
    }
    if (rows !== meta.tableRows) throw Error("Invalid manifest.json table size: " + name);
  }
}

async function gunzip(data, maxBytes) {
  let size = 0;
  const stream = new Blob([data]).stream().pipeThrough(new DecompressionStream("gzip"))
    .pipeThrough(new TransformStream({
      transform(chunk, controller) {
        size += chunk.byteLength;
        if (size > maxBytes) throw Error("Decompressed data exceeds its row count");
        controller.enqueue(chunk);
      }
    }));
  return new Response(stream).arrayBuffer();
}

function seededRandom(seed) {
  // Mulberry32 with an unsigned 32-bit state and a result in [0, 1).
  return () => {
    seed = (seed + 0x6d2b79f5) >>> 0;
    let value = Math.imul(seed ^ (seed >>> 15), seed | 1);
    value ^= value + Math.imul(value ^ (value >>> 7), value | 61);
    return ((value ^ (value >>> 14)) >>> 0) / 0x100000000;
  };
}

// Keep this export in the form recognized by the site's standalone HTML generator.
export function load(source, options) {
  return loadData(source, options);
}

async function loadData(source, {onProgress} = {}) {
  async function read(file) {
    const data = await source.read(file);
    if (!(data instanceof ArrayBuffer)) throw TypeError(file + " must be an ArrayBuffer");
    return data;
  }

  const manifest = await read("manifest.json");
  if (manifest.byteLength > 65536) throw Error("manifest.json exceeds 64 KiB");
  const meta = JSON.parse(decoder.decode(manifest));
  validateManifest(meta);

  let vocab, norms;
  const jobs = [
    {part: meta.vocab, async save(data) {
      vocab = readVocab(await gunzip(data, meta.rows * 256), meta.rows, meta.tableRows);
    }},
    {part: meta.norms, async save(data) {
      const codes = new Uint8Array(await gunzip(data, meta.tableRows));
      if (codes.length !== meta.tableRows) throw Error("Invalid norm row count");
      const {lo, hi} = meta.norms;
      norms = Float64Array.from(codes, code => lo + (hi - lo) * code / 255);
    }}
  ];

  const tables = makeDistanceTables(meta.tableRows, meta.bitsPerTable);
  for (const name of ["input", "output"]) {
    let offset = 0;
    for (const part of meta.tables[name]) {
      const start = offset;
      jobs.push({part, save(data) { tables[name].set(new Uint8Array(data), start); }});
      offset += part.bytes;
    }
  }

  const total = jobs.reduce((sum, {part}) => sum + part.bytes, 0);
  let loaded = 0, error;
  async function loadParts() {
    while (jobs.length && !error) {
      const {part, save} = jobs.shift();
      try {
        const data = await read(part.file);
        if (data.byteLength !== part.bytes) throw Error("Unexpected byte count");
        const digest = new Uint8Array(await crypto.subtle.digest("SHA-256", data));
        const hash = Array.from(digest, b => b.toString(16).padStart(2, "0")).join("");
        if (hash !== part.sha256) throw Error("SHA-256 mismatch");
        await save(data);
        loaded += part.bytes;
        onProgress?.(loaded, total);
      } catch (cause) {
        error ??= Error("Failed to load " + part.file + ": " + (cause?.message ?? cause), {cause});
      }
    }
  }
  await Promise.all(Array.from({length: 4}, loadParts));
  if (error) throw error;

  const {convert, candidates: wordCandidates, hanCandidates: hanCands, inVocab, extensions: wordExtensions} = makeEditor(vocab, tables, norms); // Modified by Qwenty
  return {
    // Modified by Qwenty: word-level candidates. Returns [{id, score, target, corr, rev, rank, spaced}] (best first, up to 20 or `wanted`).
    candidates(word, contextText = word, wanted) {
      if (typeof word !== "string" || typeof contextText !== "string") throw TypeError("word and contextText must be strings");
      if (!word.trim()) return [];
      return wordCandidates(word, contextText, wanted);
    },
    // Modified by Qwenty: Han-only candidates of a single Han character (script variants), best first.
    hanCandidates(ch, contextText = ch, wanted = 6) {
      if (typeof ch !== "string" || typeof contextText !== "string") throw TypeError("ch and contextText must be strings");
      if (!/^\p{Script=Han}$/u.test(ch)) return [];
      return hanCands(ch, contextText, wanted);
    },
    // Modified by Qwenty: longer vocabulary words starting with `prefix`, scored against `sourceWord` ([{id, target, score}]).
    extensions(prefix, sourceWord, maxExtra = 8, limit = 6) {
      if (typeof prefix !== "string" || typeof sourceWord !== "string" || !prefix) return [];
      return wordExtensions(prefix, sourceWord, maxExtra, limit);
    },
    // Modified by Qwenty: true when `word` is a token of the vocabulary (so candidates(word) can answer).
    has(word) { return typeof word === "string" && word.length > 0 && inVocab(word); },
    translate(text, {strength = 80, seed} = {}) {
      if (typeof text !== "string") throw TypeError("text must be a string");
      if (!Number.isFinite(strength) || strength < 0 || strength > 200) {
        throw RangeError("strength must be a number from 0 to 200");
      }
      if (seed !== undefined && (!Number.isInteger(seed) || seed < 0 || seed > 0xffffffff)) {
        throw RangeError("seed must be an unsigned 32-bit integer");
      }
      if (strength === 0 || !text.trim()) return text;
      return convert(text, strength, seed === undefined ? Math.random : seededRandom(seed));
    }
  };
}
