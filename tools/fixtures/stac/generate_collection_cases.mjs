// Writes collection_cases.json, the golden cases for stac-collection-test
// (#145). Each Collection case is one vendored Thing with a few edits to its
// owner config, its uploaded files or its template, and the Collection that
// canonical.mjs buildCollection gives for it, with the targetOf result the
// board gets from its upload component. The ledger start, end and the latest
// file come from canonical.mjs earliest and latestFile and the latestEnd rule
// of portolan.mjs, the box union from the same min and max that
// check-profile.mjs rebuildCollection uses. Owner configs that buildCollection
// refuses are listed with the firmware error they give. The file also holds
// latestFile results for file lists alone.
//
// Run with Node from the repo root, against a stac-opensensor checkout at the
// pinned commit with its npm dependencies installed.
//   node tools/fixtures/stac/generate_collection_cases.mjs <stac-opensensor>/scripts/canonical.mjs tools/fixtures/stac > tools/fixtures/stac/collection_cases.json
// It refuses any canonical.mjs other than the one at commit dbcc4a41.
import { createHash } from "node:crypto";
import { readFileSync } from "node:fs";
import { join, resolve } from "node:path";
import { pathToFileURL } from "node:url";

const [canonicalPath, root] = process.argv.slice(2);
if (!canonicalPath || !root)
  throw new Error("usage: generate_collection_cases.mjs <canonical.mjs> <fixture dir>");
const CANONICAL_SHA256 =
  "d79d0d34dd6040ab56abad8decd8dcecc6157f6c8547cca177d9b841f190acc5";
const actual = createHash("sha256").update(readFileSync(canonicalPath)).digest("hex");
if (actual !== CANONICAL_SHA256)
  throw new Error(`canonical.mjs is ${actual}, not the dbcc4a41 bytes`);
const canonical = await import(pathToFileURL(resolve(canonicalPath)).href);

const read = (path) => JSON.parse(readFileSync(join(root, path), "utf8"));
const BASES = {
  cores3: {
    thing: "3f2b9c1e-6a7d-4e58-9b1c-2d4f6a8e0c13",
    item: "year=2026/month=10/day=24/data_1300_0f3a9c2e5b7d41e8a6c3f0b2d9e4a713_2881-2970-0",
    template: "templates/m5stack-cores3/f4f81218dc80d1a8e6db043197a2f7180c4f075f9e8348df30eaceef44d68370.json",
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
  // tab, any other control byte and text past ASCII. The profile allows no
  // control byte in the title and the description, the providers may hold one.
  ["owner text escaped", "cores3", (c) => {
    const odd = "\"q\" \\b\tt\u0001c \u0645\u0633\u062a\u0634\u0639\u0631 \u00e9";
    const plain = "\"q\" \\b \u0645\u0633\u062a\u0634\u0639\u0631 \u00e9 \u2028";
    c.owner.title = `Osu ${plain}`;
    c.owner.description = `${c.owner.description} ${plain}`;
    // canonical.mjs keeps provider members in owner order, so name the
    // description before the roles as the board writes it.
    const { name, ...rest } = c.owner.providers[0];
    c.owner.providers[0] = { name: `${name} ${odd}`, description: odd, ...rest };
  }],
  // The template title and a description from the template stand in.
  ["no title", "cores3", (c) => {
    delete c.owner.title;
  }],
  ["no description", "crowpanel", (c) => {
    delete c.owner.description;
  }],
  // JavaScript trim() drops every Unicode space, so these count as blank.
  ["blank title and description", "waveshare", (c) => {
    c.owner.title = " \u00a0\u3000\ufeff";
    c.owner.description = "\u2028 \u2003";
  }],
  // A space that trim() keeps, U+180E, and a space inside the text.
  ["title trim keeps", "waveshare", (c) => {
    c.owner.title = " \u180e Bike ";
  }],
  // Each upload target kind and flavor of the profile. The glob and the
  // storage scheme come from canonical.mjs targetOf.
  ["s3 aws", "cores3", (c) => {
    c.owner.target = { kind: "s3", flavor: "aws", bucket: "osu-air", region: "af-south-1" };
  }],
  ["s3 generic with region", "waveshare", (c) => {
    c.owner.target = { kind: "s3", flavor: "generic", bucket: "cairo-bike", endpoint: "https://minio.example.org:9000",
      region: "us-east-1", prefix: "opensensor/things" };
  }],
  ["s3 generic bucket host", "waveshare", (c) => {
    c.owner.target = { kind: "s3", flavor: "generic", bucket: "cairo.bike", endpoint: "http://{bucket}.objects.example.net" };
  }],
  ["s3 gcs", "crowpanel", (c) => {
    c.owner.target = { kind: "s3", flavor: "gcs", bucket: "ridge-air", prefix: "air" };
  }],
  ["sourcecoop with prefix", "cores3", (c) => {
    c.owner.target = { ...c.owner.target, prefix: "ghana/2026" };
  }],
  ["azure with prefix", "crowpanel", (c) => {
    c.owner.target = { ...c.owner.target, prefix: "v1/air" };
  }],
  // The host has the producer name, compared trimmed and case folded, so the
  // Collection is no mirror and has no via link.
  ["host named like the producer", "cores3", (c) => {
    c.owner.providers[1].name = "  OSU air SENSOR owner\u3000";
    delete c.owner.source_url;
  }],
  // The owner lists the host first, the Collection lists it last.
  ["host listed first", "crowpanel", (c) => {
    c.owner.providers.reverse();
  }],
  // A mirror keeps its via link whatever the source path holds.
  ["mirror source with a path", "crowpanel", (c) => {
    c.owner.source_url = "https://ridge-air.example.org/things/b4d9?view=all#top";
  }],
  // The owner hosts, so a source_url is never published.
  ["owner host keeps no via", "waveshare", (c) => {
    c.owner.source_url = "https://example.com/elsewhere";
  }],
  // Files over three UTC years give one child link per year, 2025 to 2027.
  ["three years", "cores3", (c) => {
    const base = c.files[0];
    const y2025 = Date.UTC(2025, 11, 31, 23, 45) * 1000;
    const y2027 = Date.UTC(2027, 0, 1, 0, 0) * 1000;
    c.files.push({ ...base, name: "data_2345_0f3a9c2e5b7d41e8a6c3f0b2d9e4a713_1-90-0", window_us: y2025,
      start_us: y2025 + 412305, end_us: y2025 + 899000000 });
    c.files.push({ ...base, name: "data_0000_0f3a9c2e5b7d41e8a6c3f0b2d9e4a713_91-95-0", window_us: y2027,
      start_us: y2027 + 5000000, end_us: y2027 + 45000000 });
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

// The inputs canonical.mjs buildCollection reads for one edited case.
const inputsOf = (c) => {
  const template = typeof c.template === "string" ? read(c.template) : c.template;
  const ledger = {
    start: canonical.earliest(c.files.map((f) => canonical.rfc3339(f.start_us))),
    // portolan.mjs latestEnd, the latest end compared as instants.
    end: c.files.map((f) => canonical.rfc3339(f.end_us))
      .reduce((a, b) => (canonical.microsOf(b) > canonical.microsOf(a) ? b : a)),
    bbox: [0, 1].map((k) => Math.min(...c.files.map((f) => f.bbox[k])))
      .concat([2, 3].map((k) => Math.max(...c.files.map((f) => f.bbox[k])))),
  };
  return { template, footer: c.footer, owner: c.owner, ledger };
};

const collectionCases = CASES.map(([name, base, edit]) => {
  const c = load(base);
  edit(c);
  for (const f of c.files) {
    if (f.end_us < f.start_us) throw new Error(`${name} has a file that ends before it starts`);
  }
  const latest = canonical.latestFile(c.files.map((f, i) => ({ name: f.name, window: f.window_us, end: f.end_us, i }))).i;
  const collection = canonical.buildCollection(inputsOf(c));
  if (!collection) throw new Error(`buildCollection gives no Collection for ${name}`);
  return {
    name,
    base,
    template: c.template,
    thing: c.footer.thing.id,
    mobility: c.footer.thing.mobility,
    template_href: c.footer.template.href,
    template_sha256: c.footer.template.sha256,
    owner: c.owner,
    target: canonical.targetOf(c.owner.target, c.footer.thing.id),
    files: c.files,
    latest,
    collection,
  };
});

// Owner configs buildCollection refuses, each with the firmware error. A
// mirror needs an https source_url with a host.
const REFUSED = [
  ["mirror without source_url", "cores3", (c) => { delete c.owner.source_url; }, "no-source-url"],
  ["mirror with an http source", "crowpanel", (c) => { c.owner.source_url = "http://ridge-air.example.org"; },
    "no-source-url"],
  ["mirror source without a host", "cores3", (c) => { c.owner.source_url = "https:///opensensor"; }, "no-source-url"],
  ["mirror source in capitals", "cores3", (c) => { c.owner.source_url = "HTTPS://opensensor.space"; },
    "no-source-url"],
];
const refusedCases = REFUSED.map(([name, base, edit, error]) => {
  const c = load(base);
  edit(c);
  if (canonical.buildCollection(inputsOf(c)) !== undefined) throw new Error(`buildCollection builds ${name}`);
  return { name, base, owner: c.owner, target: canonical.targetOf(c.owner.target, c.footer.thing.id), error };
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
  refused: refusedCases,
  latest: latestCases,
}, null, 1)}\n`);
