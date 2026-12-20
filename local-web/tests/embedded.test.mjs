import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import test from "node:test";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { CORE_FILES, generateEmbedded, validateModuleImports } from "../scripts/build-embedded.mjs";

const root = resolve(dirname(fileURLToPath(import.meta.url)), "..");
const sources = Object.fromEntries(await Promise.all(CORE_FILES.map(async (name) => [
  name, await readFile(resolve(root, "src", name), "utf8"),
])));

test("tracked embedded web shell matches its sources", () => {
  const result = spawnSync(process.execPath, ["scripts/build-embedded.mjs", "--check"], {
    cwd: root,
    encoding: "utf8",
  });
  assert.equal(result.status, 0, result.stderr || result.stdout);
});

// FFmpeg's WebAssembly build is GPL. The uploader converts with the browser's own decoder and must never
// depend on, bundle or mention it, so it can never reach a customer's device or SD card.
test("the web uploader carries no FFmpeg", async () => {
  const pkg = JSON.parse(await readFile(resolve(root, "package.json"), "utf8"));
  const deps = Object.keys({ ...pkg.dependencies, ...pkg.devDependencies });
  assert.deepEqual(deps.filter((name) => /ffmpeg/i.test(name)), []);
  for (const [name, source] of Object.entries(sources)) assert.doesNotMatch(source, /ffmpeg/i, name);
});

test("firmware includes the complete native media module graph and HTML aliases", () => {
  const bundle = generateEmbedded(sources);
  for (const filename of CORE_FILES) {
    const asset = bundle.assets.find(({ path }) => path === `/${filename}`);
    assert.ok(asset, filename);
    assert.ok(asset.content.length > 0, filename);
    if (filename.endsWith(".js")) {
      assert.match(asset.type, /^text\/javascript/);
      assert.equal(asset.content, sources[filename]);
    }
  }
  for (const alias of ["/settings.html", "/upload.html"]) {
    assert.equal(bundle.assets.find(({ path }) => path === alias).content, bundle.assets[0].content);
  }
  assert.doesNotMatch(bundle.assets[0].content, /<script\b[^>]*\bsrc\s*=/);
  assert.doesNotMatch(sources["settings.js"], /^import ["']\.\/app\.js["']/m);
});

test("missing, external and non-literal core imports fail validation", () => {
  assert.throws(() => validateModuleImports({ "app.js": 'import "./missing.js";' }), /not in the firmware/);
  assert.throws(() => validateModuleImports({ "app.js": 'import { a } from "./missing.js";' }), /not in the firmware/);
  assert.throws(() => validateModuleImports({ "app.js": 'export { a } from "./missing.js";' }), /not in the firmware/);
  assert.throws(() => validateModuleImports({ "app.js": 'import("./missing.js");' }), /not in the firmware/);
  assert.throws(() => validateModuleImports({ "app.js": 'import("https://cdn.example/tool.js");' }), /not in the firmware/);
  assert.throws(() => validateModuleImports({ "app.js": 'import(modulePath);' }), /literal embedded path/);
  assert.throws(() => generateEmbedded({ ...sources, "media.js": "" }), /Empty or missing/);
});

test("every core file participates in the bundle hash", () => {
  const initial = generateEmbedded(sources).sourceHash;
  for (const name of CORE_FILES) {
    assert.notEqual(generateEmbedded({ ...sources, [name]: `${sources[name]}\n` }).sourceHash, initial, name);
  }
});

test("static routing uses only embedded assets, never the SD card", async () => {
  const server = await readFile(resolve(root, "..", "src", "local_upload_server.cpp"), "utf8");
  const handler = server.slice(server.indexOf("void handle_static_file()"), server.indexOf("void register_routes()"));
  const lookup = handler.indexOf("embedded_web_find_asset(");
  const lock = handler.indexOf("sd_mutex_lock(");
  assert.ok(lookup >= 0 && lock === -1);
  assert.match(handler.slice(lookup), /send_P\([\s\S]*return;/);
  assert.match(handler.slice(lookup), /"Cache-Control", "no-store"/);
  assert.match(handler.slice(lookup), /"X-Content-Type-Options", "nosniff"/);
});

test("generated C++ lookup returns exact flash bytes and MIME without allocation", async () => {
  const directory = await mkdtemp(resolve(tmpdir(), "framini-web-lookup-"));
  try {
    const bundle = generateEmbedded(sources);
    await writeFile(resolve(directory, "Arduino.h"), "#pragma once\n#define PROGMEM\n");
    const checks = bundle.assets.map(({ path, type, content }) => `
      { const auto *a = embedded_web_find_asset("${path}");
        assert(a && a->length == ${Buffer.byteLength(content)});
        assert(std::strcmp(a->content_type, "${type}") == 0); }
    `).join("\n");
    await writeFile(resolve(directory, "main.cpp"), `
      #include "embedded_web_shell.h"
      #include <cassert>
      #include <cstring>
      #include <cstdio>
      int main(int argc, char **argv) {
        ${checks}
        assert(!embedded_web_find_asset(nullptr));
        assert(!embedded_web_find_asset("/missing.js"));
        assert(!embedded_web_find_asset("/assets/core/ffmpeg-core.wasm"));
        if (argc == 2) { const auto *a = embedded_web_find_asset(argv[1]);
          assert(a); std::fwrite(a->data, 1, a->length, stdout); }
      }
    `);
    const compilation = spawnSync("c++", ["-std=c++17", `-I${directory}`, `-I${resolve(root, "..", "src")}`,
      resolve(root, "..", "src", "embedded_web_shell.cpp"), resolve(directory, "main.cpp"), "-o", resolve(directory, "lookup")], { encoding: "utf8" });
    assert.equal(compilation.status, 0, compilation.stderr);
    for (const { path, content } of bundle.assets) {
      const result = spawnSync(resolve(directory, "lookup"), [path], { encoding: "utf8", maxBuffer: 1024 * 1024 });
      assert.equal(result.status, 0, result.stderr);
      assert.equal(result.stdout, content, path);
    }
  } finally {
    await rm(directory, { recursive: true, force: true });
  }
});
