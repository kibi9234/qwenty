// 動作確認用クライアント: node test-client.mjs ["テキスト"] [strength]
import net from "node:net";
const text = process.argv[2] ?? "東京の空気と今日の天気。";
const strength = Number(process.argv[3] ?? 80);
const sock = net.connect("\\\\.\\pipe\\qwenty-engine");
let buf = "";
sock.setEncoding("utf8");
sock.on("error", e => { console.error("connect error:", e.message); process.exit(1); });
sock.on("connect", () => {
  sock.write(JSON.stringify({text, strength, seed: 123}) + "\n");
  sock.write(JSON.stringify({text, strength, seed: 124}) + "\n");
});
let n = 0;
sock.on("data", d => {
  buf += d;
  let i;
  while ((i = buf.indexOf("\n")) >= 0) {
    console.log(buf.slice(0, i)); buf = buf.slice(i + 1);
    if (++n === 2) sock.end();
  }
});
