// Minimal GGUF reader/rewriter used to (1) inspect the zenz model, (2) write a copy whose unsupported
// pre-tokenizer name is replaced so that stock llama.cpp can load it. Tokenization is done by Qwenty itself.
import fs from "node:fs";

const T = {UINT8: 0, INT8: 1, UINT16: 2, INT16: 3, UINT32: 4, INT32: 5, FLOAT32: 6, BOOL: 7, STRING: 8, ARRAY: 9, UINT64: 10, INT64: 11, FLOAT64: 12};
const SZ = {0: 1, 1: 1, 2: 2, 3: 2, 4: 4, 5: 4, 6: 4, 7: 1, 10: 8, 11: 8, 12: 8};

export function parseGguf(buf) {
  if (buf.toString("ascii", 0, 4) !== "GGUF") throw new Error("not a GGUF file");
  let p = 4;
  const version = buf.readUInt32LE(p); p += 4;
  const nTensors = Number(buf.readBigUInt64LE(p)); p += 8;
  const nKv = Number(buf.readBigUInt64LE(p)); p += 8;
  const str = () => { const n = Number(buf.readBigUInt64LE(p)); p += 8; const s = buf.toString("utf8", p, p + n); p += n; return s; };
  const val = t => {
    switch (t) {
      case T.STRING: return str();
      case T.UINT8: case T.BOOL: { const v = buf[p]; p += 1; return v; }
      case T.INT8: { const v = buf.readInt8(p); p += 1; return v; }
      case T.UINT16: { const v = buf.readUInt16LE(p); p += 2; return v; }
      case T.INT16: { const v = buf.readInt16LE(p); p += 2; return v; }
      case T.UINT32: { const v = buf.readUInt32LE(p); p += 4; return v; }
      case T.INT32: { const v = buf.readInt32LE(p); p += 4; return v; }
      case T.FLOAT32: { const v = buf.readFloatLE(p); p += 4; return v; }
      case T.UINT64: { const v = Number(buf.readBigUInt64LE(p)); p += 8; return v; }
      case T.INT64: { const v = Number(buf.readBigInt64LE(p)); p += 8; return v; }
      case T.FLOAT64: { const v = buf.readDoubleLE(p); p += 8; return v; }
      case T.ARRAY: {
        const et = buf.readUInt32LE(p); p += 4;
        const n = Number(buf.readBigUInt64LE(p)); p += 8;
        const a = new Array(n);
        for (let i = 0; i < n; i++) a[i] = val(et);
        return a;
      }
      default: throw new Error("bad gguf type " + t);
    }
  };
  const kv = {}, kvSpans = {};
  for (let i = 0; i < nKv; i++) {
    const start = p;
    const k = str();
    const t = buf.readUInt32LE(p); p += 4;
    const valStart = p;
    kv[k] = val(t);
    kvSpans[k] = {start, valStart, end: p, type: t};
  }
  const kvEnd = p;
  return {version, nTensors, nKv, kv, kvSpans, kvEnd};
}

// Returns a Buffer: same model, but tokenizer.ggml.pre replaced by `newPre`. Tensor data is re-aligned.
export function rewritePre(buf, newPre) {
  const g = parseGguf(buf);
  const span = g.kvSpans["tokenizer.ggml.pre"];
  if (!span) return buf;
  const align = g.kv["general.alignment"] || 32;
  // tensor infos follow the KV section
  let p = g.kvEnd;
  for (let i = 0; i < g.nTensors; i++) {
    const n = Number(buf.readBigUInt64LE(p)); p += 8 + n;
    const nd = buf.readUInt32LE(p); p += 4 + nd * 8 + 4 + 8;
  }
  const infoEnd = p;
  const oldDataStart = Math.ceil(infoEnd / align) * align;
  const sv = Buffer.alloc(8 + Buffer.byteLength(newPre));
  sv.writeBigUInt64LE(BigInt(Buffer.byteLength(newPre)), 0);
  sv.write(newPre, 8, "utf8");
  const head = Buffer.concat([buf.subarray(0, span.valStart), sv, buf.subarray(span.end, infoEnd)]);
  const newDataStart = Math.ceil(head.length / align) * align;
  const pad = Buffer.alloc(newDataStart - head.length);
  return Buffer.concat([head, pad, buf.subarray(oldDataStart)]);
}

if (process.argv[1] && process.argv[1].endsWith("gguf.mjs")) {
  const [cmd, a, b, c] = process.argv.slice(2);
  const buf = fs.readFileSync(a);
  if (cmd === "info") {
    const g = parseGguf(buf);
    for (const [k, v] of Object.entries(g.kv)) console.log(k, Array.isArray(v) ? `[array ${v.length}] ${JSON.stringify(v.slice(0, 12))}` : JSON.stringify(v));
  } else if (cmd === "patch") {
    fs.writeFileSync(b, rewritePre(buf, c || "default"));
  }
}

