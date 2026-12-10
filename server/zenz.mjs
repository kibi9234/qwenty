// Zenzai (zenz kana-kanji LM, https://huggingface.co/Miwa-Keita/zenz-v3.2-small-gguf, CC BY-SA 4.0) via llama.cpp's llama-server.
//
// - Qwenty spawns llama-server.exe (hidden, 127.0.0.1, random port) and talks HTTP to /completion.
// - The zenz GGUF declares a pre-tokenizer ("gpt2-small-japanese-char") that stock llama.cpp does not know, so
//   (a) the model file is a copy whose tokenizer.ggml.pre was changed (see zenz-gguf.mjs) and
//   (b) Qwenty tokenizes itself (byte-level BPE applied per character, using the vocab / merges inside the GGUF)
//       and sends token ids; the answer is read back as token ids and decoded here.
// - Prompt (v3, verified against AzooKeyKanaKanjiConverter ZenzPromptBuilder.swift):
//       [U+EE02 left-context] U+EE00 <input in katakana> U+EE01   ->  output kanji text, then </s>
//   (profile U+EE03 / topic U+EE04 / style U+EE05 / settings U+EE06 would precede the context; right context U+EE07.)
//   Spaces are replaced by U+3000, newlines are dropped, like the Swift implementation.
import fs from "node:fs";
import path from "node:path";
import http from "node:http";
import net from "node:net";
import crypto from "node:crypto";
import {spawn} from "node:child_process";
import {parseGguf, rewritePre} from "./zenz-gguf.mjs";
import {hiraToKata} from "./converter.mjs";

export const TAG_INPUT = "\uEE00", TAG_OUTPUT = "\uEE01", TAG_CONTEXT = "\uEE02";
const BAD_PRE = "gpt2-small-japanese-char";

// ---------------------------------------------------------------------------------------------
// Tokenizer (byte-level BPE per codepoint)
// ---------------------------------------------------------------------------------------------
function byteMaps() {
  const bs = [];
  for (let i = 33; i <= 126; i++) bs.push(i);
  for (let i = 161; i <= 172; i++) bs.push(i);
  for (let i = 174; i <= 255; i++) bs.push(i);
  const cs = bs.slice();
  let n = 0;
  for (let b = 0; b < 256; b++) if (!bs.includes(b)) { bs.push(b); cs.push(256 + n++); }
  const b2u = new Array(256), u2b = new Map();
  bs.forEach((b, i) => { b2u[b] = String.fromCharCode(cs[i]); u2b.set(String.fromCharCode(cs[i]), b); });
  return {b2u, u2b};
}

export class ZenzTokenizer {
  constructor(tokens, merges, opts = {}) {
    this.tokens = tokens;
    this.id = new Map(tokens.map((t, i) => [t, i]));
    this.rank = new Map(merges.map((m, i) => [m, i]));
    const {b2u, u2b} = byteMaps();
    this.b2u = b2u; this.u2b = u2b;
    this.unk = 0;
    this.eosIds = new Set(opts.eosIds || []);
    this.prefix = opts.prefix || [];
    this.cache = new Map();
  }
  static fromGguf(file) {
    const fd = fs.openSync(file, "r");
    try {
      // the metadata (vocab + merges) sits at the start of the file; read progressively
      for (let size = 1 << 20; size <= (32 << 20); size *= 4) {
        const buf = Buffer.alloc(size);
        const n = fs.readSync(fd, buf, 0, size, 0);
        try {
          const g = parseGguf(buf.subarray(0, n));
          return {tok: new ZenzTokenizer(g.kv["tokenizer.ggml.tokens"], g.kv["tokenizer.ggml.merges"]), meta: g};
        } catch (e) { if (n < size) throw e; }
      }
    } finally { fs.closeSync(fd); }
    throw new Error("cannot read GGUF metadata");
  }
  encodeChar(ch) {
    let r = this.cache.get(ch);
    if (r) return r;
    let parts = [...Buffer.from(ch, "utf8")].map(b => this.b2u[b]);
    for (;;) {
      let best = -1, bi = -1;
      for (let i = 0; i + 1 < parts.length; i++) {
        const rk = this.rank.get(parts[i] + " " + parts[i + 1]);
        if (rk !== undefined && (best < 0 || rk < best)) { best = rk; bi = i; }
      }
      if (bi < 0) break;
      parts.splice(bi, 2, parts[bi] + parts[bi + 1]);
    }
    r = parts.map(p => this.id.has(p) ? this.id.get(p) : this.unk);
    this.cache.set(ch, r);
    return r;
  }
  encode(text) {
    const out = [];
    for (const ch of text) out.push(...this.encodeChar(ch));
    return out;
  }
  decode(ids) {
    const bytes = [];
    for (const id of ids) {
      const t = this.tokens[id];
      if (t === undefined || id < 4) continue; // specials
      for (const c of t) { const b = this.u2b.get(c); if (b !== undefined) bytes.push(b); }
    }
    return Buffer.from(bytes).toString("utf8");
  }
}

export function preprocess(s) { return s.replace(/ /g, "\u3000").replace(/[\r\n]/g, ""); }

export function buildPrompt(reading, context) {
  let p = "";
  const ctx = preprocess(context || "");
  if (ctx) p += TAG_CONTEXT + [...ctx].slice(-20).join("");
  return p + TAG_INPUT + preprocess(hiraToKata(reading)) + TAG_OUTPUT;
}

// ---------------------------------------------------------------------------------------------
// llama-server management
// ---------------------------------------------------------------------------------------------
function freePort() {
  return new Promise((resolve, reject) => {
    const s = net.createServer();
    s.listen(0, "127.0.0.1", () => { const p = s.address().port; s.close(() => resolve(p)); });
    s.on("error", reject);
  });
}

function httpJson(port, urlPath, body, timeoutMs) {
  return new Promise((resolve, reject) => {
    const data = body ? Buffer.from(JSON.stringify(body), "utf8") : null;
    const req = http.request({host: "127.0.0.1", port, path: urlPath, method: body ? "POST" : "GET", agent: false,
      headers: data ? {"content-type": "application/json", "content-length": data.length} : {}, timeout: timeoutMs}, res => {
      const chunks = [];
      res.on("data", c => chunks.push(c));
      res.on("end", () => {
        try { resolve({status: res.statusCode, json: JSON.parse(Buffer.concat(chunks).toString("utf8") || "null")}); }
        catch (e) { reject(e); }
      });
    });
    req.on("timeout", () => req.destroy(new Error("timeout")));
    req.on("error", reject);
    req.end(body ? data : undefined);
  });
}

export class Zenz {
  /**
   * opts: {dir (server dir), cacheDir, log(fn), threads, variant ("cpu"|"cuda"|path), ctx, model, enabled}
   */
  constructor(opts) {
    this.o = opts;
    this.log = opts.log || (() => {});
    this.state = "off";      // off | starting | ready | failed
    this.port = 0;
    this.child = null;
    this.tok = null;
    this.cache = new Map();  // key -> {text}
    this.inflight = new Map();
    this.failures = 0;
    this.nextStart = 0;
    this.stopping = false;
    this.stats = {requests: 0, hits: 0, timeouts: 0};
  }

  resolve() {
    const o = this.o, here = o.dir;
    const variants = o.variant && o.variant !== "auto" ? [o.variant] : ["cuda", "cpu"];
    let exe = null, variant = null;
    for (const v of variants) {
      const f = path.isAbsolute(v) ? v : path.join(here, "llama", v, "llama-server.exe");
      if (fs.existsSync(f)) { exe = f; variant = v; break; }
    }
    let model = o.model;
    if (!model) {
      const dir = path.join(here, "zenz");
      try { model = fs.readdirSync(dir).filter(f => /\.gguf$/i.test(f)).map(f => path.join(dir, f)).sort()[0]; } catch {}
    }
    return {exe, variant, model};
  }

  // Ensures a model file stock llama.cpp can load (rewrites the pre-tokenizer name into a cache copy if needed).
  prepareModel(model) {
    const {tok, meta} = ZenzTokenizer.fromGguf(model);
    this.tok = tok;
    this.tok.eosIds = new Set([3, 2]);
    if (meta.kv["tokenizer.ggml.pre"] !== BAD_PRE) return model;
    const st = fs.statSync(model);
    const key = crypto.createHash("sha1").update(model + ":" + st.size + ":" + st.mtimeMs).digest("hex").slice(0, 12);
    const out = path.join(this.o.cacheDir, "zenz-" + key + ".gguf");
    if (!fs.existsSync(out)) {
      fs.mkdirSync(this.o.cacheDir, {recursive: true});
      const tmp = out + "." + process.pid + ".tmp";
      fs.writeFileSync(tmp, rewritePre(fs.readFileSync(model), "default"));
      fs.renameSync(tmp, out);
      this.log("zenz: wrote patched model copy " + out);
    }
    return out;
  }

  async start() {
    if (this.o.enabled === false) { this.state = "off"; return; }
    if (this.state === "starting" || this.state === "ready") return;
    const {exe, variant, model} = this.resolve();
    if (!exe || !model) { this.state = "failed"; this.log(`zenz: unavailable (exe=${exe} model=${model})`); return; }
    this.state = "starting";
    try {
      const modelFile = this.prepareModel(model);
      this.port = await freePort();
      const isCuda = variant === "cuda" || /cuda/i.test(String(variant));
      const args = ["-m", modelFile, "--host", "127.0.0.1", "--port", String(this.port), "-c", String(this.o.ctx || 512),
        "-t", String(this.o.threads || 4), "--no-webui", "-np", "1", "--no-warmup", "--log-disable"];
      if (isCuda) args.push("-ngl", "99");
      else args.push("-ngl", "0");
      this.variant = variant;
      this.child = spawn(exe, args, {windowsHide: true, stdio: "ignore", cwd: path.dirname(exe)});
      const child = this.child;
      if (this.o.onSpawn && child.pid) this.o.onSpawn(child.pid);
      child.on("exit", code => {
        if (this.child !== child) return;
        this.child = null;
        if (this.state !== "failed") this.state = "off";
        this.log("zenz: llama-server exited code=" + code);
        if (!this.stopping) this.failures++, this.nextStart = Date.now() + Math.min(60000, 2000 * 2 ** this.failures);
      });
      child.on("error", e => this.log("zenz: spawn error " + e.message));
      const t0 = Date.now();
      for (;;) {
        if (this.child !== child) throw new Error("llama-server exited during startup");
        try {
          const r = await httpJson(this.port, "/health", null, 500);
          if (r.status === 200) break;
        } catch {}
        if (Date.now() - t0 > 30000) throw new Error("llama-server startup timeout");
        await new Promise(r => setTimeout(r, 50));
      }
      this.state = "ready";
      this.failures = 0;
      this.log(`zenz: ready variant=${variant} port=${this.port} in ${Date.now() - t0} ms`);
      // warm up (first request is slow)
      this.generate("", "\u3042", 3000).catch(() => {});
    } catch (e) {
      this.log("zenz: start failed: " + (e && e.message || e));
      this.state = "failed";
      this.failures++;
      this.nextStart = Date.now() + Math.min(60000, 2000 * 2 ** this.failures);
      this.killChild();
    }
  }

  killChild() {
    const c = this.child;
    this.child = null;
    if (c) { try { c.kill(); } catch {} }
  }
  stop() { this.stopping = true; this.killChild(); this.state = "off"; }

  // restart if it died (called on requests; never blocks)
  ensureRunning() {
    if (this.o.enabled === false) return;
    if ((this.state === "off" || this.state === "failed") && Date.now() >= this.nextStart && this.failures < 8) this.start();
  }

  cached(reading, context) {
    const v = this.cache.get((context || "") + "\u0000" + reading);
    if (v !== undefined) { this.cache.delete((context || "") + "\u0000" + reading); this.cache.set((context || "") + "\u0000" + reading, v); }
    return v;
  }

  /** Greedy generation. Resolves to the kanji text; rejects on error/timeout. Always fills the cache. */
  generate(context, reading, hardTimeoutMs = 5000) {
    const key = (context || "") + "\u0000" + reading;
    if (this.cache.has(key)) return Promise.resolve(this.cache.get(key));
    if (this.inflight.has(key)) return this.inflight.get(key);
    if (this.state !== "ready") return Promise.reject(new Error("zenz not ready"));
    const prompt = this.tok.encode(buildPrompt(reading, context));
    const nPredict = Math.min(120, reading.length * 2 + 8);
    this.stats.requests++;
    const p = httpJson(this.port, "/completion", {
      prompt, n_predict: nPredict, temperature: 0, top_k: 1, cache_prompt: true, return_tokens: true, stream: false,
      samplers: ["top_k"], n_probs: 0
    }, hardTimeoutMs).then(r => {
      if (r.status !== 200 || !r.json) throw new Error("llama-server status " + r.status);
      const ids = r.json.tokens || [];
      const cut = [];
      for (const id of ids) { if (this.tok.eosIds.has(id)) break; cut.push(id); }
      const text = this.tok.decode(cut).replace(/\u3000/g, " ").trim();
      if (!text) throw new Error("empty output");
      this.cache.set(key, text);
      if (this.cache.size > 500) this.cache.delete(this.cache.keys().next().value);
      return text;
    }).finally(() => this.inflight.delete(key));
    p.catch(() => {});
    this.inflight.set(key, p);
    p.catch(e => { if (this.state === "ready" && !this.child) this.state = "off"; });
    return p;
  }

  isPending(context, reading) { return this.inflight.has((context || "") + "\u0000" + reading); }

  /** Waits up to budgetMs; resolves to text or null (request keeps running to fill the cache). */
  async convert(context, reading, budgetMs) {
    this.ensureRunning();
    const hit = this.cached(reading, context);
    if (hit !== undefined) { this.stats.hits++; return hit; }
    if (this.state !== "ready") return null;
    let p;
    try { p = this.generate(context, reading); } catch { return null; }
    let timer;
    const timeout = new Promise(r => { timer = setTimeout(() => r(null), budgetMs); });
    try {
      const v = await Promise.race([p, timeout]);
      if (v === null) this.stats.timeouts++;
      return v;
    } catch { return null; } finally { clearTimeout(timer); }
  }
}

