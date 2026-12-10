// Qwenty kana-kanji converter (Mozc OSS dictionary + connection matrix, Viterbi lattice).
//
//   dictionary : server/mozc-dict/dictionary00..09.txt   (reading \t lid \t rid \t cost \t surface)
//   matrix     : server/mozc-dict/connection_single_column.txt  (N, then N*N costs, index = rid_left * N + lid_right)
//   ids        : server/mozc-dict/id.def  (POS names; used to decide which words attach to the previous word)
//
// The text files are compiled once into a compact binary cache (typed arrays, ~60 MB) in
// %LOCALAPPDATA%\Qwenty\cache and loaded from there on later starts. The build runs in a worker thread so
// that the server's event loop (v1 protocol) is never blocked by it.
import fs from "node:fs";
import path from "node:path";
import {fileURLToPath} from "node:url";
import {Worker, isMainThread, parentPort, workerData} from "node:worker_threads";

export const CACHE_VERSION = 4;
const DICT_FILES = Array.from({length: 10}, (_, i) => `dictionary0${i}.txt`);
const CLS_CONTENT = 0, CLS_ATTACH = 1, CLS_PREFIX = 2;

// ------------------------------------------------------------------------------------------------
// POS classification (id.def feature string -> segment behaviour)
// ------------------------------------------------------------------------------------------------
export function classifyFeature(feature) {
  const p = feature.split(","), pos = p[0], p1 = p[1] || "";
  if (pos === "助詞" || pos === "助動詞") return CLS_ATTACH;
  if (pos === "名詞" && (p1 === "接尾" || p1 === "非自立" || p1 === "特殊")) return CLS_ATTACH;
  if ((pos === "動詞" || pos === "形容詞") && (p1 === "非自立" || p1 === "接尾")) return CLS_ATTACH;
  if (pos === "動詞" && (p[4] || "").includes("スル")) return CLS_ATTACH; // 開発|します -> 開発します
  if (pos === "記号") {
    if (p1 === "句点" || p1 === "読点" || p1 === "括弧閉") return CLS_ATTACH;
    if (p1 === "括弧開") return CLS_PREFIX;
    return CLS_CONTENT;
  }
  if (pos === "接頭詞") return CLS_PREFIX;
  return CLS_CONTENT;
}

// ------------------------------------------------------------------------------------------------
// Cache build
// ------------------------------------------------------------------------------------------------
function sourceSignature(dictDir) {
  const parts = ["v" + CACHE_VERSION];
  for (const f of [...DICT_FILES, "connection_single_column.txt", "id.def"]) {
    const st = fs.statSync(path.join(dictDir, f));
    parts.push(f + ":" + st.size);
  }
  return parts.join("|");
}

export function buildCache(dictDir, outFile) {
  const t0 = Date.now();
  const sig = sourceSignature(dictDir);

  // id.def
  const names = [];
  for (const line of fs.readFileSync(path.join(dictDir, "id.def"), "utf8").split(/\r?\n/)) {
    const m = /^(\d+) (.*)$/.exec(line);
    if (m) names[+m[1]] = m[2];
  }

  // connection matrix
  const cb = fs.readFileSync(path.join(dictDir, "connection_single_column.txt"));
  let p = 0;
  const readInt = () => {
    while (p < cb.length && (cb[p] < 0x30 || cb[p] > 0x39) && cb[p] !== 0x2d) p++;
    let neg = false;
    if (cb[p] === 0x2d) { neg = true; p++; }
    let v = 0;
    while (p < cb.length && cb[p] >= 0x30 && cb[p] <= 0x39) v = v * 10 + cb[p++] - 0x30;
    return neg ? -v : v;
  };
  const N = readInt();
  const conn = new Int16Array(N * N);
  for (let i = 0; i < N * N; i++) {
    let v = readInt();
    conn[i] = v > 32767 ? 32767 : v < -32768 ? -32768 : v;
  }
  for (let i = 0; i < N; i++) names[i] ??= "";

  // dictionary
  const readings = [], surfaces = [];
  let lids = new Uint16Array(1 << 21), rids = new Uint16Array(1 << 21), costs = new Uint16Array(1 << 21);
  let E = 0;
  for (const f of DICT_FILES) {
    const text = fs.readFileSync(path.join(dictDir, f), "utf8");
    let pos = 0;
    const len = text.length;
    while (pos < len) {
      let nl = text.indexOf("\n", pos);
      if (nl < 0) nl = len;
      const line = text.slice(pos, nl);
      pos = nl + 1;
      if (!line) continue;
      const a = line.indexOf("\t"), b = line.indexOf("\t", a + 1), c = line.indexOf("\t", b + 1), d = line.indexOf("\t", c + 1);
      if (d < 0) continue;
      let e2 = line.indexOf("\t", d + 1);
      if (e2 < 0) e2 = line.length;
      if (E === lids.length) {
        const grow = a => { const n = new Uint16Array(a.length * 2); n.set(a); return n; };
        lids = grow(lids); rids = grow(rids); costs = grow(costs);
      }
      lids[E] = +line.slice(a + 1, b);
      rids[E] = +line.slice(b + 1, c);
      const cost = +line.slice(c + 1, d);
      costs[E] = cost > 65535 ? 65535 : cost < 0 ? 0 : cost;
      readings.push(line.slice(0, a));
      surfaces.push(line.slice(d + 1, e2));
      E++;
    }
  }
  const order = new Uint32Array(E);
  for (let i = 0; i < E; i++) order[i] = i;
  order.sort((x, y) => {
    const rx = readings[x], ry = readings[y];
    if (rx < ry) return -1;
    if (rx > ry) return 1;
    return costs[x] - costs[y] || x - y;
  });

  // pack
  let readCharsLen = 0, surfCharsLen = 0, R = 0;
  for (let k = 0; k < E; k++) {
    const i = order[k];
    if (k === 0 || readings[i] !== readings[order[k - 1]]) { R++; readCharsLen += readings[i].length; }
    surfCharsLen += surfaces[i].length;
  }
  const readChars = new Uint16Array(readCharsLen), readOff = new Uint32Array(R + 1), entStart = new Uint32Array(R + 1);
  const oLid = new Uint16Array(E), oRid = new Uint16Array(E), oCost = new Uint16Array(E);
  const surfChars = new Uint16Array(surfCharsLen), surfOff = new Uint32Array(E + 1);
  let r = -1, rc = 0, sc = 0;
  for (let k = 0; k < E; k++) {
    const i = order[k];
    const rd = readings[i];
    if (k === 0 || rd !== readings[order[k - 1]]) {
      r++;
      readOff[r] = rc;
      entStart[r] = k;
      for (let j = 0; j < rd.length; j++) readChars[rc++] = rd.charCodeAt(j);
    }
    oLid[k] = lids[i]; oRid[k] = rids[i]; oCost[k] = costs[i];
    surfOff[k] = sc;
    const s = surfaces[i];
    for (let j = 0; j < s.length; j++) surfChars[sc++] = s.charCodeAt(j);
  }
  readOff[R] = rc; entStart[R] = E; surfOff[E] = sc;

  const cls = new Uint8Array(N);
  for (let i = 0; i < N; i++) cls[i] = classifyFeature(names[i]);

  const sections = {readChars, readOff, entStart, lid: oLid, rid: oRid, cost: oCost, surfChars, surfOff, conn, cls};
  const meta = {magic: "QWDC", version: CACHE_VERSION, sig, N, R, E, names, sections: []};
  for (const [name, arr] of Object.entries(sections)) meta.sections.push({name, type: arr.constructor.name, length: arr.length});
  let head = Buffer.from(JSON.stringify(meta), "utf8");
  const headPad = (4 - ((head.length + 8) % 4)) % 4;
  const pre = Buffer.alloc(8);
  pre.write("QWDC", 0, "ascii");
  pre.writeUInt32LE(head.length + headPad, 4);
  const bufs = [pre, head, Buffer.alloc(headPad, 0x20)];
  for (const arr of Object.values(sections)) {
    bufs.push(Buffer.from(arr.buffer, arr.byteOffset, arr.byteLength));
    const pad = (4 - (arr.byteLength % 4)) % 4;
    if (pad) bufs.push(Buffer.alloc(pad));
  }
  fs.mkdirSync(path.dirname(outFile), {recursive: true});
  const tmp = outFile + "." + process.pid + ".tmp";
  fs.writeFileSync(tmp, Buffer.concat(bufs));
  fs.renameSync(tmp, outFile);
  return {ms: Date.now() - t0, entries: E, readings: R, N};
}

function readHeader(file) {
  const fd = fs.openSync(file, "r");
  try {
    const pre = Buffer.alloc(8);
    if (fs.readSync(fd, pre, 0, 8, 0) !== 8 || pre.toString("ascii", 0, 4) !== "QWDC") return null;
    const hl = pre.readUInt32LE(4);
    if (hl > (64 << 20)) return null;
    const hb = Buffer.alloc(hl);
    fs.readSync(fd, hb, 0, hl, 8);
    return JSON.parse(hb.toString("utf8"));
  } finally { fs.closeSync(fd); }
}

export function cacheIsFresh(dictDir, cacheFile) {
  try {
    const h = readHeader(cacheFile);
    return !!h && h.version === CACHE_VERSION && h.sig === sourceSignature(dictDir);
  } catch { return false; }
}

// Builds the cache in a worker thread (resolves when done). No-op when the cache is fresh.
export function ensureCache(dictDir, cacheFile) {
  if (cacheIsFresh(dictDir, cacheFile)) return Promise.resolve({built: false});
  return new Promise((resolve, reject) => {
    const w = new Worker(fileURLToPath(import.meta.url), {workerData: {qwentyBuild: {dictDir, cacheFile}}});
    w.once("message", m => (m && m.error ? reject(new Error(m.error)) : resolve({built: true, ...m})));
    w.once("error", reject);
    w.once("exit", code => { if (code) reject(new Error("cache build worker exited " + code)); });
  });
}
if (!isMainThread && workerData && workerData.qwentyBuild) {
  try { parentPort.postMessage(buildCache(workerData.qwentyBuild.dictDir, workerData.qwentyBuild.cacheFile)); }
  catch (e) { parentPort.postMessage({error: String(e && e.stack || e)}); }
}

// ------------------------------------------------------------------------------------------------
// Dictionary (typed-array views over the cache file)
// ------------------------------------------------------------------------------------------------
export class Dict {
  constructor(buf) {
    if (buf.byteOffset % 4) buf = Buffer.from(buf); // views need 4-byte alignment
    if (buf.toString("ascii", 0, 4) !== "QWDC") throw new Error("bad dictionary cache");
    const hl = buf.readUInt32LE(4);
    const meta = JSON.parse(buf.toString("utf8", 8, 8 + hl));
    if (meta.version !== CACHE_VERSION) throw new Error("dictionary cache version mismatch");
    let off = 8 + hl;
    const types = {Uint16Array, Uint32Array, Int16Array, Uint8Array};
    for (const s of meta.sections) {
      const T = types[s.type];
      this[s.name] = new T(buf.buffer, buf.byteOffset + off, s.length);
      off += (s.length * T.BYTES_PER_ELEMENT + 3) & ~3;
    }
    this.N = meta.N; this.R = meta.R; this.E = meta.E; this.names = meta.names;
    this.idNoun = this.names.findIndex(n => n.startsWith("名詞,一般,*,*,*,*,*"));
    this.idNum = this.names.findIndex(n => n.startsWith("名詞,数,*"));
    this.idSym = this.names.findIndex(n => n.startsWith("記号,一般,*"));
    const find = (prefix, fb) => { const k = this.names.findIndex(n => n.startsWith(prefix)); return k < 0 ? fb : k; };
    this.idComma = find("記号,読点", this.idSym);
    this.idPeriod = find("記号,句点", this.idSym);
    this.idOpen = find("記号,括弧開", this.idSym);
    this.idClose = find("記号,括弧閉", this.idSym);
    if (this.idNoun < 0) this.idNoun = 1851;
    if (this.idNum < 0) this.idNum = this.idNoun;
    if (this.idSym < 0) this.idSym = this.idNoun;
    this.bytes = buf.byteLength;
  }
  surface(e) {
    const a = this.surfOff[e], b = this.surfOff[e + 1];
    return stringFrom(this.surfChars, a, b);
  }
  // Calls cb(length, firstEntry, endEntry) for every dictionary reading that is a prefix of text[i..].
  walk(text, i, cb) {
    const {readChars: rc, readOff: ro} = this;
    let lo = 0, hi = this.R;
    const n = text.length;
    for (let L = 1; i + L <= n; L++) {
      const c = text.charCodeAt(i + L - 1);
      // readings in [lo,hi) share the first L-1 chars; the exact (L-1)-length one (if any) sorts first
      if (L > 1 && lo < hi && ro[lo + 1] - ro[lo] === L - 1) lo++;
      let a = lo, b = hi; // first with char >= c
      while (a < b) { const m = (a + b) >> 1; if (rc[ro[m] + L - 1] < c) a = m + 1; else b = m; }
      let a2 = a, b2 = hi; // first with char > c
      while (a2 < b2) { const m = (a2 + b2) >> 1; if (rc[ro[m] + L - 1] <= c) a2 = m + 1; else b2 = m; }
      lo = a; hi = a2;
      if (lo >= hi) return;
      if (ro[lo + 1] - ro[lo] === L) cb(L, this.entStart[lo], this.entStart[lo + 1]);
    }
  }
  // exact reading lookup -> [first, end) entry range or null
  exact(text) {
    let found = null;
    this.walk(text, 0, (L, a, b) => { if (L === text.length) found = [a, b]; });
    return found;
  }
}

function stringFrom(arr, a, b) {
  const n = b - a;
  if (n === 1) return String.fromCharCode(arr[a]);
  if (n <= 64) return String.fromCharCode.apply(null, arr.subarray(a, b));
  let s = "";
  for (let i = a; i < b; i += 4096) s += String.fromCharCode.apply(null, arr.subarray(i, Math.min(b, i + 4096)));
  return s;
}

export async function loadDict(cacheFile) {
  const buf = await fs.promises.readFile(cacheFile);
  return new Dict(buf);
}

// ------------------------------------------------------------------------------------------------
// Kana helpers
// ------------------------------------------------------------------------------------------------
export function hiraToKata(s) {
  let o = "";
  for (const ch of s) {
    const c = ch.codePointAt(0);
    o += c >= 0x3041 && c <= 0x3096 ? String.fromCodePoint(c + 0x60) : ch;
  }
  return o;
}
export function kataToHira(s) {
  let o = "";
  for (const ch of s) {
    const c = ch.codePointAt(0);
    o += c >= 0x30a1 && c <= 0x30f6 ? String.fromCodePoint(c - 0x60) : ch;
  }
  return o;
}
const isHira = c => (c >= 0x3041 && c <= 0x3096) || c === 0x30fc || c === 0x309d || c === 0x309e;
const isKata = c => (c >= 0x30a1 && c <= 0x30fa) || c === 0x30fc;
const isDigit = c => c >= 0x30 && c <= 0x39;
const isAlnum = c => isDigit(c) || (c >= 0x41 && c <= 0x5a) || (c >= 0x61 && c <= 0x7a);

// ------------------------------------------------------------------------------------------------
// Converter
// ------------------------------------------------------------------------------------------------
const MAX_PER_SPAN = 40;     // lattice entries kept per (start, end) span
const UNK_KANA = 11000;      // single unknown kana
const MAX_CANDIDATES = 30;

class MinHeap {
  constructor() { this.a = []; }
  get size() { return this.a.length; }
  push(x) {
    const a = this.a; a.push(x);
    let i = a.length - 1;
    while (i > 0) { const p = (i - 1) >> 1; if (a[p].f <= x.f) break; a[i] = a[p]; i = p; }
    a[i] = x;
  }
  pop() {
    const a = this.a, top = a[0], x = a.pop();
    if (a.length) {
      let i = 0; const n = a.length;
      for (;;) {
        let c = 2 * i + 1; if (c >= n) break;
        if (c + 1 < n && a[c + 1].f < a[c].f) c++;
        if (a[c].f >= x.f) break;
        a[i] = a[c]; i = c;
      }
      a[i] = x;
    }
    return top;
  }
}

export class Converter {
  constructor(dict) {
    this.d = dict;
    this.stamp = new Int32Array(dict.N);
    this.stampId = 0;
  }

  conn(rid, lid) { return this.d.conn[rid * this.d.N + lid]; }

  // ---- lattice ----
  // cuts: sorted interior boundaries; nodes may not cross them.
  buildLattice(reading, cuts) {
    const d = this.d, n = reading.length;
    const nodes = [], starts = Array.from({length: n + 1}, () => []), ends = Array.from({length: n + 1}, () => []);
    const cutAt = new Uint8Array(n + 1);
    if (cuts) for (const c of cuts) if (c > 0 && c < n) cutAt[c] = 1;
    const crosses = (s, e) => { if (!cuts) return false; for (let k = s + 1; k < e; k++) if (cutAt[k]) return true; return false; };
    const add = (s, e, lid, rid, cost, ent, surf) => {
      const node = {i: nodes.length, s, e, lid, rid, cost, ent, surf};
      nodes.push(node); starts[s].push(node); ends[e].push(node);
    };
    for (let i = 0; i < n; i++) {
      let any = false;
      d.walk(reading, i, (L, es, ee) => {
        if (crosses(i, i + L)) return;
        any = true;
        const seen = new Set();
        let kept = 0;
        for (let k = es; k < ee && kept < MAX_PER_SPAN; k++) {
          const key = d.lid[k] * 4096 + d.rid[k];
          const sf = d.surface(k);
          const kk = key + "/" + sf;
          if (seen.has(kk)) continue;
          seen.add(kk); kept++;
          add(i, i + L, d.lid[k], d.rid[k], d.cost[k], k, sf);
        }
      });
      // unknown words
      const c = reading.charCodeAt(i);
      let e = i + 1;
      if (isKata(c)) { while (e < n && isKata(reading.charCodeAt(e)) && !crosses(i, e + 1)) e++; add(i, e, d.idNoun, d.idNoun, 6000 + 800 * (e - i), -1, reading.slice(i, e)); }
      else if (isDigit(c)) { while (e < n && isDigit(reading.charCodeAt(e)) && !crosses(i, e + 1)) e++; add(i, e, d.idNum, d.idNum, 4000, -1, reading.slice(i, e)); }
      else if (isAlnum(c)) { while (e < n && isAlnum(reading.charCodeAt(e)) && !crosses(i, e + 1)) e++; add(i, e, d.idNoun, d.idNoun, 4000, -1, reading.slice(i, e)); }
      else if (!any) {
        const ch = reading[i];
        const hira = isHira(c);
        let id = hira ? d.idNoun : d.idSym;
        if ("、，,".includes(ch)) id = d.idComma;
        else if ("。．.！？!?".includes(ch)) id = d.idPeriod;
        else if ("「『（([【［".includes(ch)) id = d.idOpen;
        else if ("」』）)]】］".includes(ch)) id = d.idClose;
        add(i, i + 1, id, id, hira ? UNK_KANA : 5000, -1, ch);
      }
    }
    return {reading, n, nodes, starts, ends};
  }

  // forward Viterbi over (a sub-range of) a lattice. leftRid/rightLid = neighbouring context ids (0 = BOS/EOS).
  // Returns the best final cost and the last node; fills node.g / node.prev.
  newState(lat) { return {g: new Float64Array(lat.nodes.length).fill(Infinity), prev: new Array(lat.nodes.length).fill(null)}; }

  viterbi(lat, lo, hi, leftRid, rightLid, nodeOk, st) {
    const d = this.d, N = d.N, conn = d.conn, G = st.g, PREV = st.prev;
    const predRid = [], predG = [], predNode = [];
    for (let pos = lo; pos < hi; pos++) {
      const sl = lat.starts[pos];
      if (!sl.length) continue;
      predRid.length = 0; predG.length = 0; predNode.length = 0;
      if (pos === lo) { predRid.push(leftRid); predG.push(0); predNode.push(null); }
      else {
        this.stampId++;
        const sid = this.stampId, idx = this.stampIdx || (this.stampIdx = new Int32Array(N));
        for (const p of lat.ends[pos]) {
          const pg = G[p.i];
          if (p.s < lo || pg === Infinity || (nodeOk && !nodeOk(p))) continue;
          if (this.stamp[p.rid] === sid) { const j = idx[p.rid]; if (pg < predG[j]) { predG[j] = pg; predNode[j] = p; } }
          else { this.stamp[p.rid] = sid; idx[p.rid] = predRid.length; predRid.push(p.rid); predG.push(pg); predNode.push(p); }
        }
        if (!predRid.length) continue;
      }
      const np = predRid.length;
      for (const node of sl) {
        if (node.e > hi || (nodeOk && !nodeOk(node))) continue;
        let best = Infinity, bn = null;
        const base = node.lid;
        for (let j = 0; j < np; j++) {
          const c = predG[j] + conn[predRid[j] * N + base];
          if (c < best) { best = c; bn = predNode[j]; }
        }
        G[node.i] = best + node.cost; PREV[node.i] = bn;
      }
    }
    let best = Infinity, last = null;
    for (const p of lat.ends[hi]) {
      if (p.s < lo || G[p.i] === Infinity || (nodeOk && !nodeOk(p))) continue;
      const c = G[p.i] + conn[p.rid * N + rightLid];
      if (c < best) { best = c; last = p; }
    }
    return {cost: best, last, st};
  }

  pathOf(last, st) {
    const w = [];
    for (let n = last; n; n = st.prev[n.i]) w.push(n);
    return w.reverse();
  }

  // Exact N-best (A*) over the already-Viterbi'd range [lo,hi): returns up to `limit` {cost, words}.
  nbest(lat, lo, hi, leftRid, rightLid, limit, maxPops, nodeOk, st) {
    const d = this.d, N = d.N, conn = d.conn, G = st.g;
    const heap = new MinHeap();
    for (const p of lat.ends[hi]) {
      if (p.s < lo || G[p.i] === Infinity || (nodeOk && !nodeOk(p))) continue;
      const acc = conn[p.rid * N + rightLid];
      heap.push({f: G[p.i] + acc, node: p, acc, next: null});
    }
    const out = [];
    let pops = 0;
    while (heap.size && out.length < limit && pops++ < maxPops) {
      const it = heap.pop();
      if (it.node.s === lo) {
        const words = [];
        for (let x = it; x; x = x.next) words.push(x.node);
        out.push({cost: it.f - 0, words});
        continue;
      }
      const node = it.node;
      for (const p of lat.ends[node.s]) {
        if (p.s < lo || G[p.i] === Infinity || (nodeOk && !nodeOk(p))) continue;
        const acc = it.acc + node.cost + conn[p.rid * N + node.lid];
        heap.push({f: G[p.i] + acc, node: p, acc, next: it});
      }
    }
    return out;
  }

  // ---- segmentation ----
  // Group words into bunsetsu-like segments using POS classes of the left id.
  groupWords(words) {
    const cls = this.d.cls, segs = [];
    let cur = null, pendingPrefix = false;
    for (const w of words) {
      const c = cls[w.lid];
      if (!cur || (c !== CLS_ATTACH && !pendingPrefix)) { cur = []; segs.push(cur); }
      cur.push(w);
      pendingPrefix = c === CLS_PREFIX;
    }
    return segs;
  }

  /**
   * Convert a hiragana reading.
   * @param {string} reading
   * @param {number[]|null} cuts  explicit interior boundaries (offsets in UTF-16 units); null = automatic
   * @returns plan object (use .segments)
   */
  analyze(reading, cuts) {
    const n = reading.length;
    if (cuts) cuts = [...new Set(cuts.filter(c => Number.isInteger(c) && c > 0 && c < n))].sort((a, b) => a - b);
    const lat = this.buildLattice(reading, cuts && cuts.length ? cuts : null);
    const res = this.viterbi(lat, 0, n, 0, 0, null, this.newState(lat));
    if (!res.last) return {reading, lat, segments: [], cost: Infinity, cuts: cuts || []};
    const words = this.pathOf(res.last, res.st);
    let groups;
    if (cuts && cuts.length) {
      groups = [];
      let cur = null, ci = 0;
      for (const w of words) {
        if (!cur || (ci < cuts.length && w.s >= cuts[ci])) {
          while (ci < cuts.length && w.s >= cuts[ci]) ci++;
          cur = []; groups.push(cur);
        }
        cur.push(w);
      }
    } else groups = this.groupWords(words);
    const segments = groups.map(g => ({s: g[0].s, e: g[g.length - 1].e, words: g, reading: reading.slice(g[0].s, g[g.length - 1].e)}));
    return {reading, lat, segments, cost: res.cost, cuts: segments.slice(1).map(s => s.s)};
  }

  ctxOf(plan, i) {
    const segs = plan.segments;
    const left = i > 0 ? segs[i - 1].words[segs[i - 1].words.length - 1].rid : 0;
    const right = i + 1 < segs.length ? segs[i + 1].words[0].lid : 0;
    return {left, right};
  }

  // The "head" of a segment = everything before the trailing run of attached function words; tail = that run.
  splitHeadTail(seg) {
    const cls = this.d.cls, w = seg.words;
    let k = w.length;
    while (k > 1 && cls[w[k - 1].lid] === CLS_ATTACH) k--;
    return {head: w.slice(0, k), tail: w.slice(k)};
  }

  // Kanji (dictionary) candidates for segment i, best first: [{text, cost}]
  segmentKanji(plan, i, limit = MAX_CANDIDATES) {
    const d = this.d, N = d.N, conn = d.conn, seg = plan.segments[i];
    const {left, right} = this.ctxOf(plan, i);
    const {head, tail} = this.splitHeadTail(seg);
    const out = new Map();
    const put = (text, cost, extra) => {
      const o = out.get(text);
      if (!o || cost < o.cost) out.set(text, {text, cost, ...extra});
    };
    const bestText = seg.words.map(w => w.surf).join("");
    let bestCost = 0;
    {
      let prev = left;
      for (const w of seg.words) { bestCost += conn[prev * N + w.lid] + w.cost; prev = w.rid; }
      bestCost += conn[prev * N + right];
    }
    put(bestText, -1e9, {best: true}); // the path of the plan (Viterbi or Zenzai-aligned) always comes first

    // head alternatives: every dictionary entry with exactly the head reading, tail kept as in the best path
    const headEnd = head[head.length - 1].e;
    const hr = plan.reading.slice(seg.s, headEnd);
    const tailText = tail.map(w => w.surf).join("");
    let tailInner = 0;
    for (let k = 1; k < tail.length; k++) tailInner += conn[tail[k - 1].rid * N + tail[k].lid];
    for (const w of tail) tailInner += w.cost;
    const range = d.exact(hr);
    if (range) {
      for (let k = range[0]; k < range[1]; k++) {
        let c = conn[left * N + d.lid[k]] + d.cost[k];
        if (tail.length) c += conn[d.rid[k] * N + tail[0].lid] + tailInner + conn[tail[tail.length - 1].rid * N + right];
        else c += conn[d.rid[k] * N + right];
        put(d.surface(k) + tailText, c, {head: true});
      }
    }
    // compound alternatives (multi-word paths) via A*
    const lat = plan.lat;
    const sub = nd => nd.s >= seg.s && nd.e <= seg.e;
    const r = this.viterbi(lat, seg.s, seg.e, left, right, sub, this.newState(lat));
    if (r.last) {
      for (const p of this.nbest(lat, seg.s, seg.e, left, right, 12, 800, sub, r.st)) put(p.words.map(w => w.surf).join(""), p.cost, {});
    }

    const list = [...out.values()].sort((a, b) => a.cost - b.cost);
    return list.slice(0, limit);
  }

  /** Full candidate list for a segment (kanji, then hiragana / katakana). Qwenese entries are added by the caller. */
  segmentCandidates(plan, i, limit = MAX_CANDIDATES) {
    const seg = plan.segments[i];
    const kanji = this.segmentKanji(plan, i, limit);
    const list = [];
    const seen = new Set();
    const hira = seg.reading, kata = hiraToKata(seg.reading);
    for (const c of kanji) {
      if (seen.has(c.text)) continue;
      seen.add(c.text);
      list.push({text: c.text, kind: c.text === hira ? "hiragana" : c.text === kata ? "katakana" : "kanji"});
    }
    if (!seen.has(hira)) { seen.add(hira); list.push({text: hira, kind: "hiragana"}); }
    if (!seen.has(kata)) { seen.add(kata); list.push({text: kata, kind: "katakana"}); }
    return list.slice(0, limit + 2);
  }

  /** Surfaces helper for the head word used for Qwenese lookup: {word, tail} of the segment's best path. */
  headWord(plan, i) {
    const seg = plan.segments[i];
    if (seg.pseudo) { // character-aligned fallback segment: tail text was taken from the Mozc analysis
      const text = seg.words[0].surf, t = seg.tailText && text.endsWith(seg.tailText) && text.length > seg.tailText.length ? seg.tailText : "";
      return {word: text.slice(0, text.length - t.length), tail: t};
    }
    const {head, tail} = this.splitHeadTail(seg);
    return {word: head.map(w => w.surf).join(""), tail: tail.map(w => w.surf).join("")};
  }

  /** Units for the Qwenese layer: the words of segment i; function words (attached class) are not editable. */
  qwUnits(plan, i) {
    const seg = plan.segments[i];
    if (seg.pseudo) {
      const {word, tail} = this.headWord(plan, i);
      return tail ? [{text: word, edit: true}, {text: tail, edit: false}] : [{text: word, edit: true}];
    }
    const cls = this.d.cls;
    return seg.words.map(w => ({text: w.surf, edit: cls[w.lid] !== CLS_ATTACH}));
  }

  // ---- Zenzai alignment ----
  /**
   * Finds a lattice path whose surfaces concatenate to `text` and whose readings concatenate to plan.reading.
   * Besides dictionary / unknown-word nodes, literal pass-through nodes (kana that stay as they are) are allowed.
   * Returns a new plan (same lattice, segments re-derived from the path) or null.
   */
  alignPlan(plan, text, cuts) {
    const d = this.d, N = d.N, conn = d.conn, reading = plan.reading, lat = plan.lat, n = reading.length, m = text.length;
    if (!m) return null;
    const cutAt = new Uint8Array(n + 1);
    if (cuts) for (const c of cuts) if (c > 0 && c < n) cutAt[c] = 1;
    const crosses = (s, e) => { for (let k = s + 1; k < e; k++) if (cutAt[k]) return true; return false; };
    // states per reading position: Map(j -> {g, rid, prev(state), node})
    const states = Array.from({length: n + 1}, () => new Map());
    states[0].set(0, {g: 0, rid: 0, prev: null, node: null});
    const relax = (i, j, e, k, node) => {
      const st = states[i].get(j);
      const lid = node.lid;
      const g = st.g + conn[st.rid * N + lid] + node.cost;
      const cur = states[e].get(k);
      if (!cur || g < cur.g) states[e].set(k, {g, rid: node.rid, prev: st, node});
    };
    const lit = (s, e, surf) => {
      const hira = reading.charCodeAt(s) >= 0x3041 && reading.charCodeAt(s) <= 0x3096;
      const L = e - s;
      return {s, e, lid: d.idNoun, rid: d.idNoun, cost: hira ? UNK_KANA * L : 6000 + 800 * L, ent: -1, surf};
    };
    for (let i = 0; i < n; i++) {
      const row = states[i];
      if (!row.size) continue;
      for (const [j] of row) {
        for (const node of lat.starts[i]) {
          if (crosses(node.s, node.e) && cuts) continue;
          const sf = node.surf;
          if (text.startsWith(sf, j)) relax(i, j, node.e, j + sf.length, node);
        }
        // literal pass-through of kana (hiragana as is, or written in katakana)
        const hk = reading.slice(i, i + 1);
        for (const form of [reading, null]) {
          let L = 0;
          while (i + L < n && j + L < m && !crosses(i, i + L + 1)) {
            const rc = reading[i + L], tc = text[j + L];
            const ok = form ? tc === rc : tc === hiraToKata(rc) && tc !== rc;
            if (!ok || !(isHira(reading.charCodeAt(i + L)) || isKata(reading.charCodeAt(i + L)))) break;
            L++;
          }
          if (!form && L === 0) continue;
          if (L > 0) {
            const run = isHira(reading.charCodeAt(i)) && form;
            // hiragana: one node per character (keeps particle grouping meaningful); katakana: whole run
            if (run) relax(i, j, i + 1, j + 1, lit(i, i + 1, text.slice(j, j + 1)));
            else relax(i, j, i + L, j + L, lit(i, i + L, text.slice(j, j + L)));
          }
        }
      }
    }
    const fin = states[n].get(m);
    if (!fin) return null;
    const words = [];
    for (let s = fin; s && s.node; s = s.prev) words.push(s.node);
    words.reverse();
    return this.planFromWords(plan, words, cuts, fin.g);
  }

  planFromWords(plan, words, cuts, cost) {
    let groups;
    if (cuts && cuts.length) {
      groups = [];
      let cur = null, ci = 0;
      for (const w of words) {
        if (!cur || (ci < cuts.length && w.s >= cuts[ci])) {
          while (ci < cuts.length && w.s >= cuts[ci]) ci++;
          cur = []; groups.push(cur);
        }
        cur.push(w);
      }
    } else groups = this.groupWords(words);
    const reading = plan.reading;
    const segments = groups.map(g => ({s: g[0].s, e: g[g.length - 1].e, words: g, reading: reading.slice(g[0].s, g[g.length - 1].e)}));
    return {reading, lat: plan.lat, segments, cost, cuts: segments.slice(1).map(s => s.s), zenz: "aligned"};
  }

  /**
   * Fallback when no exact path exists: keep the Mozc segmentation (readings) and distribute `text` over the
   * segments with a character-level LCS alignment against the Mozc best text.
   */
  approxPlan(plan, text) {
    const segs = plan.segments;
    if (!segs.length) return null;
    const mozc = segs.map(s => s.words.map(w => w.surf).join(""));
    const mt = mozc.join("");
    const a = [...mt], b = [...text];
    const A = a.length, B = b.length;
    if (A * B > 400000) return null;
    const dp = Array.from({length: A + 1}, () => new Uint16Array(B + 1));
    for (let i = A - 1; i >= 0; i--) for (let j = B - 1; j >= 0; j--)
      dp[i][j] = a[i] === b[j] ? dp[i + 1][j + 1] + 1 : Math.max(dp[i + 1][j], dp[i][j + 1]);
    const map = new Int32Array(A + 1).fill(-1); // mozc char index -> text index of its match
    for (let i = 0, j = 0; i < A && j < B;) {
      if (a[i] === b[j]) { map[i] = j; i++; j++; }
      else if (dp[i + 1][j] >= dp[i][j + 1]) i++; else j++;
    }
    map[A] = B;
    // boundary k (before mozc char c) -> first matched text index at or after c
    const bounds = [];
    let c = 0;
    for (let k = 0; k < segs.length - 1; k++) {
      c += [...mozc[k]].length;
      let t = -1;
      for (let x = c; x <= A; x++) if (map[x] >= 0) { t = map[x]; break; }
      bounds.push(t < 0 ? B : t);
    }
    const out = [];
    let prevT = 0, prevSeg = null;
    const ends = [...bounds, B];
    for (let k = 0; k < segs.length; k++) {
      const endT = Math.max(prevT, ends[k]);
      const piece = b.slice(prevT, endT).join("");
      if (!piece) { // empty piece: merge this reading into the previous segment
        if (prevSeg) { prevSeg.e = segs[k].e; prevSeg.reading = plan.reading.slice(prevSeg.s, prevSeg.e); prevSeg.words[0].e = prevSeg.e; prevSeg.words[0].rid = segs[k].words[segs[k].words.length - 1].rid; }
        else prevT = endT;
        continue;
      }
      const sw = segs[k].words;
      const word = {s: segs[k].s, e: segs[k].e, lid: sw[0].lid, rid: sw[sw.length - 1].rid, cost: 3000, ent: -1, surf: piece};
      const {tail} = this.splitHeadTail(segs[k]);
      prevSeg = {s: segs[k].s, e: segs[k].e, words: [word], reading: segs[k].reading, pseudo: true, tailText: tail.map(w => w.surf).join("")};
      out.push(prevSeg);
      prevT = endT;
    }
    if (prevT < B && out.length) out[out.length - 1].words[0].surf += b.slice(prevT).join("");
    if (!out.length) return null;
    return {reading: plan.reading, lat: plan.lat, segments: out, cost: plan.cost, cuts: out.slice(1).map(s => s.s), zenz: "approx"};
  }
}
