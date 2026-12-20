// Isolated fixture: only the firmware bundle exists; there is no SD /www.
import { createServer } from "node:http";
import { readFile } from "node:fs/promises";
import { fileURLToPath } from "node:url";
import { CORE_FILES, generateEmbedded } from "../scripts/build-embedded.mjs";

const sourceRoot = fileURLToPath(new URL("../src/", import.meta.url));
const sources = Object.fromEntries(await Promise.all(CORE_FILES.map(async (name) => [
  name, await readFile(`${sourceRoot}/${name}`, "utf8"),
])));
const bundle = generateEmbedded(sources);
const routes = new Map(bundle.assets.map((asset) => [asset.path, asset]));
const aliases = { "/": "/index.html", "/upload": "/upload.html", "/settings": "/settings.html" };
createServer((request, response) => {
  const path = new URL(request.url, "http://localhost").pathname;
  const asset = routes.get(aliases[path] || path);
  if (request.method !== "GET" || !asset) {
    response.writeHead(404, { "Content-Type": "application/json" });
    response.end(JSON.stringify({ error: "Not found" }));
    return;
  }
  response.writeHead(200, {
    "Content-Type": asset.type, "Cache-Control": "no-store",
    "X-Content-Type-Options": "nosniff", "X-Framini-Web-Bundle": bundle.sourceHash,
  });
  response.end(asset.content);
}).listen(Number(process.env.PORT || 8123), "127.0.0.1", () => console.log("Framini firmware-only UI fixture ready"));
