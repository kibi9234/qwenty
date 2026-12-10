// Shared in-process loader for the Qwenese eval / tools: Mozc converter + Qwenese engine (no pipe, no Zenzai).
import os from "node:os";
import path from "node:path";
import {readFile} from "node:fs/promises";
import {fileURLToPath} from "node:url";
import {ensureCache, loadDict, Converter} from "../converter.mjs";

const here = path.dirname(fileURLToPath(import.meta.url)), server = path.join(here, "..");
export const serverDir = server;

export async function loadAll() {
  const cacheFile = path.join(process.env.QWENTY_TEST_CACHE || process.env.QWENTY_CACHE || path.join(os.tmpdir(), "qwenty-test-cache"), "mozc-dict.bin");
  await ensureCache(path.join(server, "mozc-dict"), cacheFile);
  const conv = new Converter(await loadDict(cacheFile));
  const {load} = await import("../vendor/engine.js");
  const data = new URL("../data/", import.meta.url);
  const engine = await load({async read(f) { const b = await readFile(new URL(f, data)); return b.buffer.slice(b.byteOffset, b.byteOffset + b.byteLength); }});
  return {conv, engine};
}
