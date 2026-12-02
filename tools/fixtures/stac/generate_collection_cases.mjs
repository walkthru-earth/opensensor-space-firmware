// Writes collection_cases.json, the golden cases for stac-collection-test
// (#145). Each Collection case is one vendored Thing with a few edits to its
// owner config, its uploaded files or its template, and the Collection that
// canonical.mjs buildCollection gives for it. The ledger start and the latest
// file come from canonical.mjs earliest and latestFile, the box union from
// the same min and max that check-profile.mjs rebuildCollection uses. The file
// also holds latestFile results for file lists alone.
//
// Run with Node from the repo root, against a stac-opensensor checkout at the
// pinned commit with its npm dependencies installed.
//   node tools/fixtures/stac/generate_collection_cases.mjs <stac-opensensor>/scripts/canonical.mjs tools/fixtures/stac > tools/fixtures/stac/collection_cases.json
// It refuses any canonical.mjs other than the one at commit 204365f9.
import { createHash } from "node:crypto";
import { readFileSync } from "node:fs";
import { join, resolve } from "node:path";
import { pathToFileURL } from "node:url";

const [canonicalPath, root] = process.argv.slice(2);
if (!canonicalPath || !root)
  throw new Error("usage: generate_collection_cases.mjs <canonical.mjs> <fixture dir>");
const CANONICAL_SHA256 =
  "157821ff8dbc53331b4a035385594badb67ccbd3cb0cff294111049dca37c478";
const actual = createHash("sha256").update(readFileSync(canonicalPath)).digest("hex");
if (actual !== CANONICAL_SHA256)
  throw new Error(`canonical.mjs is ${actual}, not the 204365f9 bytes`);
const canonical = await import(pathToFileURL(resolve(canonicalPath)).href);

const read = (path) => JSON.parse(readFileSync(join(root, path), "utf8"));
const BASES = {
  cores3: {
    thing: "3f2b9c1e-6a7d-4e58-9b1c-2d4f6a8e0c13",
    item: "year=2026/month=10/day=24/data_1300_0f3a9c2e5b7d41e8a6c3f0b2d9e4a713_2881-2970-0",
    template: "templates/m5stack-cores3/3b4d8500a19f42c6743b0f7d725276c96ca14a0c249f613048603afbc3cfaff9.json",
  },
  waveshare: {
    thing: "7c1e4b9a-3d52-4f86-a0b7-e9d2c5f81a46",
    item: "year=2026/month=10/day=24/data_0815_5e9d0c7b31a84f62b8d47a10c3e6f295_412-487-0",
    template: "templates/waveshare-esp32-s3-sim7670g/a8605aafb6f76b794e9e7fb32927be6d203afeeb14527206c0e49c1eb0436809.json",
  },
  crowpanel: {
    thing: "b4d9e2a7-5c31-4f08-9e6a-1a7c3f2d8e54",
    item: "year=2026/month=11/day=14/data_0900_c81d4e2f9a3b47d6b0e5f1a2c7d93e48_1-90-0",
    template: "templates/elecrow-crowpanel-epaper-42/e7279c4edbe87071e4a51889124a43d7ffcd1977c79c8575887ae35bdee10903.json",
  },
};

// One uploaded file as the board summarizes it. Times are int64 microseconds.
const fileOf = (item, rotation) => {
  const start = canonical.microsOf(item.properties.start_datetime);
  return {
    name: item.id,
    window_us: canonical.windowOf(start, rotation).getTime() * 1000,
    start_us: start,
    end_us: canonical.microsOf(item.properties.end_datetime),
    bbox: item.bbox,
  };
};
const load = (base) => {
  const { thing, item, template } = BASES[base];
  const itemPath = `${item.split("/").pop()}.rows.json`;
  const fixture = read(`fixtures/thing=${thing}/${itemPath}`);
  const footer = read(fixture.footer);
  return {
    template: template,
    footer,
    owner: read(`fixtures/thing=${thing}/owner.json`),
    files: [fileOf(read(`examples/thing=${thing}/${item}.json`), footer.file.rotation_interval_s)],
  };
};
const at = (us) => ({ start_us: us, window_us: us - (us % 900000000) });

// Each case starts from a base and applies an edit to its inputs.
const CASES = [
  ["cores3", "cores3", () => {}],
  ["waveshare", "waveshare", () => {}],
  ["crowpanel", "crowpanel", () => {}],
  ["owner contacts", "cores3", (c) => {
    c.owner.contacts = [{ name: "Osu air sensor owner", roles: ["technical"] }];
  }],
  // Owner text is typed by a person, so it may hold a quote, a backslash, a
  // tab, any other control byte and text past ASCII.
  ["owner text escaped", "cores3", (c) => {
    const odd = "\"q\" \\b\tt\u0001c \u0645\u0633\u062a\u0634\u0639\u0631 \u00e9";
    c.owner.title = `Osu ${odd}`;
    c.owner.description = `${c.owner.description} ${odd}`;
    // canonical.mjs keeps provider members in owner order, so name the
    // description before the roles as the board writes it.
    const { name, ...rest } = c.owner.providers[0];
    c.owner.providers[0] = { name: `${name} ${odd}`, description: odd, ...rest };
  }],
  ["no title", "cores3", (c) => {
    delete c.owner.title;
  }],
  ["owner primary", "cores3", (c) => {
    c.owner.primary = "pm10_atmospheric_ug_m3";
  }],
  ["no column hints", "cores3", (c) => {
    delete c.owner.columns;
  }],
  ["one scale named", "crowpanel", (c) => {
    delete c.owner.columns.pm10_mass_ug_m3["opensensor:scale"];
    delete c.owner.primary;
  }],
  ["three providers", "waveshare", (c) => {
    c.owner.providers.splice(1, 0, {
      name: "Cairo cycling club",
      description: "Rides the bike",
      roles: ["processor"],
      url: "https://example.org/club",
    });
  }],
  // canonical.mjs passes providers through, so no roles means no member.
  ["provider without roles", "waveshare", (c) => {
    c.owner.providers.push({ name: "Cairo cycling club", url: "https://example.org/club" });
  }],
  // 13:00:00Z sorts after 13:00:00.5Z as text but comes first as an instant.
  ["instants not text", "cores3", (c) => {
    const second = Math.floor(c.files[0].start_us / 1e6) * 1e6;
    c.files.push({ ...c.files[0], name: "data_1300_0f3a9c2e5b7d41e8a6c3f0b2d9e4a713_2971-2971-0",
      ...at(second + 500000), end_us: second + 500000, bbox: [-0.2, 5.59, -0.19, 5.6] });
    c.files.push({ ...c.files[0], name: "data_1300_0f3a9c2e5b7d41e8a6c3f0b2d9e4a713_2972-2972-0",
      ...at(second), end_us: second, bbox: [-0.18, 5.61, -0.17, 5.62] });
  }],
  // A moving Thing south and west of 0, 0, with later files.
  ["moving southwest", "waveshare", (c) => {
    const base = c.files[0];
    c.files = [
      { ...base, bbox: [-70.66, -33.46, -70.6, -33.42] },
      { ...base, name: "data_0830_5e9d0c7b31a84f62b8d47a10c3e6f295_488-577-0",
        ...at(base.start_us + 900000000), end_us: base.end_us + 900000000,
        bbox: [-70.7, -33.5, -70.65, -33.44] },
      { ...base, name: "data_0830_5e9d0c7b31a84f62b8d47a10c3e6f295_578-580-0",
        ...at(base.start_us + 901000000), end_us: base.end_us + 899000000,
        bbox: [-70.61, -33.41, 0.1 + 0.2, 1e-7] },
    ];
  }],
  // The same window and end, so the greater name wins.
  ["name breaks the tie", "crowpanel", (c) => {
    const base = c.files[0];
    c.files = [
      { ...base, name: "data_0900_c81d4e2f9a3b47d6b0e5f1a2c7d93e48_91-180-0" },
      base,
      { ...base, name: "data_0900_c81d4e2f9a3b47d6b0e5f1a2c7d93e48_1-90-1" },
    ];
  }],
  // A template with its own scales and primary. The owner scale wins over
  // the template one, a template column keeps its scale, an owner hint
  // replaces a template hint in place, and an unused scale is dropped.
  ["template scales", "cores3", (c) => {
    const template = structuredClone(read(c.template));
    const pm25 = c.owner.scales["who-2021-pm25"];
    const pm10 = c.owner.scales["who-2021-pm10"];
    template["opensensor:primary"] = "pm1_atmospheric_ug_m3";
    template["opensensor:scales"] = {
      "who-2021-pm25": { ...pm25, guideline: 16 },
      "who-2021-pm10": pm10,
      "example-unused": { ...pm25, guideline: 5 },
    };
    for (const column of template.item_assets.data["table:columns"]) {
      if (column.name === "pm10_atmospheric_ug_m3") {
        column.title = "PM10 from the template";
        column["opensensor:scale"] = "who-2021-pm10";
      }
    }
    c.template = template;
    c.owner.scales = { "who-2021-pm25": pm25 };
    delete c.owner.columns.pm10_atmospheric_ug_m3["opensensor:scale"];
  }],
];

const collectionCases = CASES.map(([name, base, edit]) => {
  const c = load(base);
  edit(c);
  const template = typeof c.template === "string" ? read(c.template) : c.template;
  const latest = canonical.latestFile(c.files.map((f, i) => ({ name: f.name, window: f.window_us, end: f.end_us, i }))).i;
  const ledger = {
    start: canonical.earliest(c.files.map((f) => canonical.rfc3339(f.start_us))),
    bbox: [0, 1].map((k) => Math.min(...c.files.map((f) => f.bbox[k])))
      .concat([2, 3].map((k) => Math.max(...c.files.map((f) => f.bbox[k])))),
  };
  return {
    name,
    base,
    template: c.template,
    thing: c.footer.thing.id,
    mobility: c.footer.thing.mobility,
    template_href: c.footer.template.href,
    template_sha256: c.footer.template.sha256,
    owner: c.owner,
    files: c.files,
    latest,
    collection: canonical.buildCollection({ template, footer: c.footer, owner: c.owner, ledger }),
  };
});

// latestFile alone. Window and end are microseconds, compared as numbers.
// latestFile never reads the start, so each start falls as the window rises
// and a writer that orders by start picks another file.
const W = 1792846800000000;
const LATEST = [
  [["b", W + 2, 1], ["a", W + 1, 9]],
  [["a", W + 1, 9], ["b", W + 1, 8]],
  [["b", W + 1, 8], ["a", W + 1, 8]],
  [["data_0900_a", W, W + 1], ["data_0900_B", W, W + 1]],
  [["data_0900_9", W, W + 1], ["data_0900_10", W, W + 1]],
  [["x", W, W + 1], ["x_", W, W + 1], ["x", W, W]],
  [["c", W, W + 899999999], ["a", W + 900000000, W + 900000001], ["b", W + 900000000, W + 900000001]],
  [["only", W, W]],
  // Two equal files, the first one stays.
  [["same", W, W], ["same", W, W]],
  // Past ASCII, UTF-16 order and UTF-8 byte order agree below U+E000.
  [["data_\u00e9", W, W], ["data_z", W, W]],
];
const latestCases = LATEST.flatMap((pair) => [pair, [...pair].reverse()]).map((list) => {
  const files = list.map(([name, window_us, end_us]) => ({ name, window_us, start_us: 2 * W - window_us, end_us }));
  const winner = canonical.latestFile(files.map((f, i) => ({ name: f.name, window: f.window_us, end: f.end_us, i })));
  return { files, latest: winner.i };
});

process.stdout.write(`${JSON.stringify({
  canonical_sha256: CANONICAL_SHA256,
  collections: collectionCases,
  latest: latestCases,
}, null, 1)}\n`);
