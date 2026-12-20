import { cp, mkdir, readdir, rm, stat } from "node:fs/promises";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { CORE_FILES, buildEmbedded } from "./build-embedded.mjs";

const root = resolve(dirname(fileURLToPath(import.meta.url)), "..");
const dist = resolve(root, "dist");

await buildEmbedded();

await rm(dist, { recursive: true, force: true });
await mkdir(dist, { recursive: true });

for (const filename of CORE_FILES) {
  await cp(resolve(root, "src", filename), resolve(dist, filename));
}
await cp(resolve(root, "src", "index.html"), resolve(dist, "settings.html"));
await cp(resolve(root, "src", "index.html"), resolve(dist, "upload.html"));

async function listFiles(directory, prefix = "") {
  const output = [];
  for (const entry of await readdir(directory, { withFileTypes: true })) {
    const relative = prefix ? `${prefix}/${entry.name}` : entry.name;
    if (entry.isDirectory()) output.push(...await listFiles(resolve(directory, entry.name), relative));
    else output.push(relative);
  }
  return output;
}

const files = (await listFiles(dist)).sort();
const required = [
  ...CORE_FILES,
  "settings.html",
  "upload.html",
];
for (const filename of required) {
  if (!files.includes(filename) || (await stat(resolve(dist, filename))).size === 0) {
    throw new Error(`Offline build is missing required file: ${filename}`);
  }
}

console.log(`Built offline static site in ${dist}`);
for (const filename of files) {
  const { size } = await stat(resolve(dist, filename));
  console.log(`${String(size).padStart(10)}  ${filename}`);
}
