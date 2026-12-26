// Deterministic 16x16 technical-button icons for protocol v150.
import { readFileSync, writeFileSync } from "node:fs";
import { fileURLToPath } from "node:url";
import { PNG } from "pngjs";

const outDir = fileURLToPath(new URL("../packs/Placer_RP/textures/items/", import.meta.url));
const lockRows = [
  "................",
  "....DDDDDD......",
  "...DWWWWWWD.....",
  "..DW......WD....",
  "..DW......WD....",
  "..DW......WD....",
  ".DDDDDDDDDDDD...",
  ".DGGGGGGGGGGD...",
  ".DGggggggggGD...",
  ".DGGGGGGGGGGD...",
  ".DGGGGKKGGGGD...",
  ".DGGGGKKGGGGD...",
  ".DGGGGKKGGGGD...",
  ".DGggGGGGggGD...",
  ".DDDDDDDDDDDD...",
  "................",
];
const unlockRows = [
  "................",
  "....DDDDDD......",
  "...DWWWWWWD.....",
  "..DW......WD....",
  "..DW......WD....",
  "..DW............",
  "..DW............",
  ".DDDDDDDDDDDD...",
  ".DGGGGGGGGGGD...",
  ".DGggggggggGD...",
  ".DGGGGGGGGGGD...",
  ".DGGGGKKGGGGD...",
  ".DGGGGKKGGGGD...",
  ".DGggGGGGggGD...",
  ".DDDDDDDDDDDD...",
  "................",
];
const palette = {
  D: [49, 37, 25, 255],
  W: [132, 145, 152, 255],
  G: [222, 165, 38, 255],
  g: [255, 214, 92, 255],
  K: [64, 43, 21, 255],
  U: [222, 165, 38, 255],
};
palette.U = [70, 170, 112, 255];

function render(rows, unlocked) {
  const png = new PNG({ width: 16, height: 16 });
  for (let y = 0; y < 16; y += 1) {
    for (let x = 0; x < 16; x += 1) {
      let key = rows[y][x];
      if (unlocked && (key === "G" || key === "g")) key = key === "G" ? "U" : "g";
      const rgba = palette[key] ?? [0, 0, 0, 0];
      const offset = (y * 16 + x) * 4;
      png.data[offset] = rgba[0];
      png.data[offset + 1] = rgba[1];
      png.data[offset + 2] = rgba[2];
      png.data[offset + 3] = rgba[3];
    }
  }
  return PNG.sync.write(png);
}

for (const [name, rows, unlocked] of [
  ["ec_lock_icon.png", lockRows, false],
  ["ec_unlock_icon.png", unlockRows, true],
]) {
  const output = render(rows, unlocked);
  const target = outDir + name;
  let previous;
  try {
    previous = readFileSync(target);
  } catch {
    previous = undefined;
  }
  if (previous === undefined || !previous.equals(output)) writeFileSync(target, output);
}
