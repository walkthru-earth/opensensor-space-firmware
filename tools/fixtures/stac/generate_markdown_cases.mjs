// Writes markdown_cases.json, the golden cases for stac-markdown-test (#144).
// Each case is one Thing Collection and the README.md and AGENTS.md that
// portolan.mjs renderCollectionReadme and renderCollectionAgents give for it.
// The Collections are every Collection of collection_cases.json, named by
// its case, then the cores3 Collection with edits that reach each branch of
// the renderers and the 120 column wrap. An edited Collection is written as
// its members in order, each [key] when it equals the cores3 member and
// [key, value] when the edit changed it. Collections the renderers cannot
// read are listed with the firmware error they give, and whether
// portolan.mjs throws for them.
//
// Run with Node from the repo root, against a stac-opensensor checkout at the
// pinned commit with its npm dependencies installed.
//   node tools/fixtures/stac/generate_markdown_cases.mjs <stac-opensensor>/scripts/portolan.mjs tools/fixtures/stac > tools/fixtures/stac/markdown_cases.json
// It refuses any portolan.mjs other than the one at commit d5d891f9.
import { createHash } from "node:crypto";
import { readFileSync } from "node:fs";
import { join, resolve } from "node:path";
import { pathToFileURL } from "node:url";

const [portolanPath, root] = process.argv.slice(2);
if (!portolanPath || !root)
  throw new Error("usage: generate_markdown_cases.mjs <portolan.mjs> <fixture dir>");
const PORTOLAN_SHA256 =
  "f87a8ac6d769d3892e9d604c380e2e4acca2429ec9cca909c7d90c4e6e52b23f";
const actual = createHash("sha256").update(readFileSync(portolanPath)).digest("hex");
if (actual !== PORTOLAN_SHA256)
  throw new Error(`portolan.mjs is ${actual}, not the d5d891f9 bytes`);
const portolan = await import(pathToFileURL(resolve(portolanPath)).href);

const collections = JSON.parse(readFileSync(join(root, "collection_cases.json"), "utf8")).collections;
const copy = (value) => JSON.parse(JSON.stringify(value));
const base = (name) => copy(collections.find((c) => c.name === name).collection);
const columns = (doc) => doc.item_assets.data["table:columns"];
const column = (doc, name) => columns(doc).find((c) => c.name === name);
const upload = (doc) => doc["storage:schemes"].upload;

// A long text with code spans and links that hold spaces, a word longer than
// the width, characters past U+FFFF that count twice, and runs of spaces.
const LONG =
  "Air quality at the north gate, measured every ten seconds by a board on a pole. "
  + "Read it with `SELECT * FROM read_parquet('s3://bucket/a b c/*.parquet') WHERE value IS NOT NULL` "
  + "or follow [the owner page with a long title](https://example.org/a%20b) for more. "
  + "\u{1F600}\u{1F600}\u{1F600} wide characters count twice, "
  + "x".repeat(130) + " and  two  spaces  stay  together  only  when  the  line  is  short. "
  + "Unicode \u00e9t\u00e9 and \u0645\u0633\u062a\u0634\u0639\u0631 count once per code unit.";

const EDITS = [
  ["long description wraps", (d) => {
    d.description = LONG;
  }],
  ["description just at the width", (d) => {
    d.description = "w".repeat(119) + "\u{1F600}";
  }],
  ["description one past the width", (d) => {
    d.description = "w".repeat(119) + " \u{1F600}";
  }],
  // 121 code units with a space, so it wraps where 120 would not.
  ["description one unit past the width", (d) => {
    d.description = "w".repeat(118) + " \u{1F600}";
  }],
  ["escapes in owner text", (d) => {
    d.title = "Gate <A> | [north] \\ east";
    d.description = "Uses <b>, a | pipe, [brackets] and a \\ backslash.";
    d.providers[0].name = "Producer <x> | [y]";
    d.providers.at(-1).name = "Host \\ z";
  }],
  ["long glob wraps an Access line", (d) => {
    const folder = `opensensor-space/${"deep-folder/".repeat(30)}thing=${d.id}`;
    d["partition:glob"] = `s3://walkthru-earth/${folder}/year=*/month=*/day=*/*.parquet`;
  }],
  ["column hints", (d) => {
    const pm = column(d, "pm25_ug_m3") ?? columns(d)[3];
    pm.title = "PM2.5 | mass [fine] <ug>";
    const first = columns(d)[1];
    delete first.title;
    first["opensensor:property"] = "https://example.org/props/air_temperature";
    first["cf:standard_name"] = "air_temperature";
    const second = columns(d)[2];
    delete second.title;
    second["opensensor:property"] = "http://example.org/props/x";
    delete second["cf:standard_name"];
    const third = columns(d).at(-1);
    delete third.title;
    third["opensensor:property"] = "urn:opensensor:property:battery|level";
    delete third.unit;
    delete third.roles;
  }],
  // A table row past the width with spaces in it, which never wraps.
  ["long column title stays on one row", (d) => {
    const c = column(d, "pm25_ug_m3") ?? columns(d)[3];
    c.title = "Fine particulate matter mass concentration, atmospheric correction, "
      + "as the sensor reports it over one ten second sample";
  }],
  // A gs glob whose bucket a storage entry names. accessOf keeps no entry
  // for gs, so the text never points at storage:schemes.
  ["gs glob beside a storage entry", (d) => {
    d["partition:glob"] = d["partition:glob"].replace("s3://", "gs://");
  }],
  ["column with no property", (d) => {
    const c = columns(d).at(-1);
    delete c.title;
    delete c["opensensor:property"];
  }],
  ["no primary", (d) => {
    delete d["opensensor:primary"];
  }],
  ["primary with a finite gate", (d) => {
    d["opensensor:primary"] = "pm25_ug_m3";
    column(d, "pm25_ug_m3")["opensensor:valid_when"] = { column: "sensor_status", finite: true };
  }],
  ["primary with a string gate", (d) => {
    d["opensensor:primary"] = "pm25_ug_m3";
    column(d, "pm25_ug_m3")["opensensor:valid_when"] = { column: "pms_mode", equals: "it's ok" };
  }],
  ["primary with a number gate", (d) => {
    d["opensensor:primary"] = "pm25_ug_m3";
    column(d, "pm25_ug_m3")["opensensor:valid_when"] = { column: "sensor_status", equals: -2.5 };
  }],
  ["primary with a boolean gate", (d) => {
    d["opensensor:primary"] = "pm25_ug_m3";
    column(d, "pm25_ug_m3")["opensensor:valid_when"] = { column: "pms_ok", equals: false, finite: false };
  }],
  ["primary with a null gate", (d) => {
    d["opensensor:primary"] = "pm25_ug_m3";
    column(d, "pm25_ug_m3")["opensensor:valid_when"] = { column: "pms_ok", equals: null };
  }],
  // The names and values that portolan.mjs sqlName and sqlText quote.
  ["names that SQL must quote", (d) => {
    d["opensensor:primary"] = "2nd pm";
    column(d, "pm25_ug_m3")["opensensor:valid_when"] = { column: "pm ok", equals: 1 };
    column(d, "pm25_ug_m3").name = "2nd pm";
    d.item_assets.data["table:primary_datetime"] = "utc-time";
  }],
  ["finite gate on a name that starts with a digit", (d) => {
    d["opensensor:primary"] = "pm25_ug_m3";
    column(d, "pm25_ug_m3")["opensensor:valid_when"] = { column: "2nd_ok", finite: true };
  }],
  ["a quote in the values of the store", (d) => {
    Object.assign(upload(d), { platform: "https://o'brien.example.org", region: "it's here" });
    d["partition:glob"] = d["partition:glob"].replace("/thing=", "/o'brien/thing=");
  }],
  ["primary gate not an object", (d) => {
    d["opensensor:primary"] = "pm25_ug_m3";
    column(d, "pm25_ug_m3")["opensensor:valid_when"] = null;
  }],
  ["primary that is no column", (d) => {
    d["opensensor:primary"] = "nope";
  }],
  ["no measurement column", (d) => {
    for (const c of columns(d)) if (c.roles?.[0] === "physicalMeasurement") c.roles = ["auxiliary"];
  }],
  ["one measurement column", (d) => {
    let seen = false;
    for (const c of columns(d)) {
      if (c.roles?.[0] !== "physicalMeasurement") continue;
      if (seen) c.roles = ["auxiliary"];
      seen = true;
    }
  }],
  ["no primary geometry", (d) => {
    delete d.item_assets.data["table:primary_geometry"];
  }],
  ["three licensors and producers", (d) => {
    d.providers.unshift({ name: "Alpha", roles: ["licensor", "producer"] },
      { name: "Beta", roles: ["producer"] });
  }],
  ["no licensor", (d) => {
    for (const p of d.providers) p.roles = (p.roles ?? []).filter((r) => r !== "licensor");
  }],
  ["host with email", (d) => {
    const host = d.providers.at(-1);
    delete host.url;
    host.email = "data@walkthru.earth";
  }],
  // Both set, the url is the contact.
  ["host with url and email", (d) => {
    d.providers.at(-1).email = "data@walkthru.earth";
  }],
  ["host with an empty url", (d) => {
    const host = d.providers.at(-1);
    host.url = "";
    host.email = "data@walkthru.earth";
  }],
  ["custom-s3 with region", (d) => {
    Object.assign(upload(d), { platform: "https://minio.example.org:9000", region: "eu-west-1", title: "MinIO" });
  }],
  ["custom-s3 over http with a bucket host", (d) => {
    Object.assign(upload(d), { platform: "http://{bucket}.objects.example.net" });
    delete upload(d).region;
    delete upload(d).title;
  }],
  ["custom-s3 with an empty title", (d) => {
    upload(d).title = "";
  }],
  ["storage entry under another key", (d) => {
    d["storage:schemes"] = { other: { type: "aws-s3", platform: "https://x", bucket: "else", region: "a" },
      upload: upload(d) };
  }],
];

// Collections the renderers cannot read, each with the firmware error.
const REFUSED = [
  ["glob of another form", (d) => { d["partition:glob"] = "s3://walkthru-earth/x/*.parquet"; }, "no-access"],
  ["https glob", (d) => { d["partition:glob"] = d["partition:glob"].replace("s3://", "https://"); }, "no-access"],
  ["no storage entry for the bucket", (d) => { upload(d).bucket = "else"; }, "no-access"],
  ["aws-s3 without region", (d) => {
    Object.assign(upload(d), { type: "aws-s3" });
    delete upload(d).region;
  }, "no-access"],
  ["custom-s3 without scheme", (d) => { upload(d).platform = "data.source.coop"; }, "no-access"],
  ["ms-azure for an s3 glob", (d) => { upload(d).type = "ms-azure"; }, "no-access"],
  ["delete character in the region", (d) => { upload(d).region = "eu\u007fwest"; }, "bad-collection"],
  ["control character past ASCII in the glob", (d) => {
    d["partition:glob"] = d["partition:glob"].replace("/thing=", "/a\u0085b/thing=");
  }, "bad-collection"],
  ["last control character in the primary datetime", (d) => {
    d.item_assets.data["table:primary_datetime"] = "utc\u009f";
  }, "bad-collection"],
  ["no template link", (d) => {
    d.links = d.links.filter((l) => !(l.rel === "describedby" && l.type === "application/json"));
  }, "bad-collection"],
  ["no dictionary link", (d) => {
    d.links = d.links.filter((l) => l.type !== "text/plain");
  }, "bad-collection"],
  ["no providers", (d) => { d.providers = []; }, "bad-collection"],
];

// The members of an edited Collection, against the cores3 Collection.
const BASE = base("cores3");
const membersOf = (doc) => Object.entries(doc).map(([key, value]) =>
  (JSON.stringify(value) === JSON.stringify(BASE[key]) ? [key] : [key, value]));

const render = (doc) => {
  try {
    return { readme: portolan.renderCollectionReadme(doc), agents: portolan.renderCollectionAgents(doc) };
  } catch (error) {
    return { throws: String(error) };
  }
};

const cases = [];
for (const c of collections) {
  const out = render(c.collection);
  if (out.throws) throw new Error(`${c.name} throws ${out.throws}`);
  cases.push({ name: c.name, collection_case: c.name, ...out });
}
for (const [name, edit] of EDITS) {
  const doc = base("cores3");
  edit(doc);
  const out = render(doc);
  if (out.throws) throw new Error(`${name} throws ${out.throws}`);
  cases.push({ name, members: membersOf(doc), ...out });
}
const refused = REFUSED.map(([name, edit, error]) => {
  const doc = base("cores3");
  edit(doc);
  return { name, members: membersOf(doc), error, throws: "throws" in render(doc) };
});

process.stdout.write(`${JSON.stringify({
  source: "stac-opensensor d5d891f9e78fcb07909211db6fd7d9035fb989ff scripts/portolan.mjs",
  portolan_sha256: PORTOLAN_SHA256,
  width: 120,
  cases,
  refused,
}, null, 1)}\n`);
