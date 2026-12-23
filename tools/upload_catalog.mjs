// Runs the catalog host job of stac-opensensor for one store. Start it with `pixi run upload-catalog`, which passes the
// pinned checkout of that repository as the first argument.
//
// The planner, the documents and the list of names a host may write are the spec's, scripts/catalog-host.mjs.
// This file adds four things.
// 1. A File Item counts only when its Parquet file is there too.
// 2. The plan goes into a local folder. Only --upload changes the store.
// 3. Every document is checked with the spec's validators before anything is written.
// 4. An upload carries Cache-Control, no-cache, since these names are written again and again.
import { createHash } from 'node:crypto';
import { existsSync, lstatSync, mkdirSync, readFileSync, readdirSync, realpathSync, rmSync, statSync, writeFileSync } from 'node:fs';
import { createRequire } from 'node:module';
import { BlockList, isIPv4 } from 'node:net';
import { dirname, join, relative, resolve, sep } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { parseArgs } from 'node:util';

const PLAN_FILE = 'upload-catalog-plan.json';
const DEFAULT_OUT = fileURLToPath(new URL('../artifacts/upload-catalog', import.meta.url));

const usage = `usage: pixi run upload-catalog <store> [--host <host.json>] [--out <folder>] [--upload]
  [--endpoint <url>] [--region <name>] [--join] [--drop <uuid>]
  <store> is a folder, s3://bucket/prefix or https://host/bucket/prefix, the folder above the thing= folders`;

class UsageError extends Error {}

// A name, an id or an error text can come from the store. Control, format and line separator characters are shown as
// \u{..}, so such a text can neither send a terminal code nor fake a line of the output.
export const printable = (text) => String(text)
  .replace(/[\p{Cc}\p{Cf}\p{Cs}\p{Zl}\p{Zp}]/gu, (ch) => `\\u{${ch.codePointAt(0).toString(16)}}`);
const say = (line) => console.log(printable(line));
const complain = (line) => console.error(printable(line));

// The S3 client and the clients of the AWS chain that trade or fetch a credential, each with one of its commands.
const sdkOf = (checkout) => {
  const load = createRequire(join(checkout, 'package.json'));
  const aws = load('@aws-sdk/client-s3');
  const nested = (name) => load(`@aws-sdk/nested-clients/${name}`);
  const [sts, sso, oidc, signin] = ['sts', 'sso', 'sso-oidc', 'signin'].map(nested);
  return {
    aws,
    getEndpointFromInstructions: createRequire(load.resolve('@aws-sdk/client-s3'))('@smithy/core/endpoints').getEndpointFromInstructions,
    credentialClients: [
      ['STS', sts.STSClient, sts.AssumeRoleWithWebIdentityCommand],
      ['SSO', sso.SSOClient, sso.GetRoleCredentialsCommand],
      ['SSO OIDC', oidc.SSOOIDCClient, oidc.CreateTokenCommand],
      ['sign-in', signin.SigninClient, signin.CreateOAuth2TokenCommand],
    ],
  };
};

export const loadSpec = async (checkout) => {
  const script = (name) => import(pathToFileURL(join(checkout, 'scripts', name)));
  return {
    ...await script('catalog-host.mjs'),
    ...await script('canonical.mjs'),
    ...await script('checks.mjs'),
    ...await script('portolan.mjs'),
    ...sdkOf(checkout),
  };
};

// The hosts a request with a credential may reach over plain http, this computer and a private IPv4 address. Anyone on
// the way reads the key id and a session token there. A board allows the private address only with its http_lan flag
// (decision 0006). Here the http address the owner typed or configured takes the place of that flag.
const LAN = new BlockList();
for (const [net, bits] of [['127.0.0.0', 8], ['10.0.0.0', 8], ['172.16.0.0', 12], ['192.168.0.0', 16]]) LAN.addSubnet(net, bits);
const mayUseHttp = (host) => host === 'localhost' || host === '[::1]' || (isIPv4(host) && LAN.check(host));

// Where a store is. Credentials never come from here, so an address that could hold one is refused.
export const addressOf = (text, { endpoint, region, upload }) => {
  if (/(^|\/)thing=[^/]*\/*$/.test(text)) throw new UsageError('a store is the folder above the thing= folders');
  if (!/^[a-z0-9]+:\/\//i.test(text)) {
    if (upload) throw new UsageError('--upload needs an object store. For a folder, copy the output into it');
    if (endpoint || region) throw new UsageError('--endpoint and --region are for an object store');
    return { folder: resolve(text) };
  }
  // The text is not repeated in these errors, since it can hold a secret.
  for (const url of [text, endpoint].filter(Boolean)) {
    if (/[?#@%]/.test(url) || !URL.canParse(url)) throw new UsageError('an address has no user, query, fragment or percent sign');
  }
  const s3 = /^s3:\/\/([^/]+)(?:\/(.*))?$/.exec(text);
  const web = /^(https?:\/\/([^/]+))\/([^/]+)(?:\/(.*))?$/.exec(text);
  if (!s3 && !web) throw new UsageError('a store is a folder, s3://bucket/prefix or https://host/bucket/prefix');
  if (web && endpoint) throw new UsageError('--endpoint goes with s3://, an https address already names its host');
  if (web && /(^|\.)amazonaws\.com$/.test(web[2])) throw new UsageError('for Amazon S3 give s3://bucket/prefix');
  const host = web ? web[1] : endpoint;
  const anonymous = Boolean(web && !upload);
  return {
    bucket: s3 ? s3[1] : web[3],
    prefix: ((s3 ? s3[2] : web[4]) ?? '').replace(/\/+$/, ''),
    endpoint: host,
    // A public address is read with no credentials. Only --upload and s3:// use the standard AWS chain.
    anonymous,
    // source.coop ignores the region and the profile names us-west-2. An unsigned read needs any value.
    region: region ?? (host === 'https://data.source.coop' ? 'us-west-2' : anonymous ? 'us-east-1' : undefined),
  };
};

export const contentTypeOf = (path) => (path.endsWith('.json') ? 'application/json' : 'text/markdown; charset=utf-8');

// The address each client really uses. Besides the typed one the SDK takes AWS_ENDPOINT_URL, its form for one service
// and endpoint_url of the profile or its services section, and it can put the bucket in front of the host. So the SDK
// itself is asked. This resolves no credential and sends nothing.
const checkEndpoints = async (spec, client, { bucket, region }) => {
  const clients = [['S3', client, spec.aws.PutObjectCommand],
    ...spec.credentialClients.map(([name, Client, Command]) => [name, new Client({ region: region ?? 'us-east-1' }), Command])];
  for (const [name, { config }, Command] of clients) {
    const { protocol, hostname } = (await spec.getEndpointFromInstructions({ Bucket: bucket }, Command, config)).url;
    if (protocol === 'https:' || (protocol === 'http:' && mayUseHttp(hostname))) continue;
    throw new UsageError(`${name} would use ${protocol}//${hostname}, and credentials go over https, or over http only to `
      + 'this computer or a private IPv4 address. Look at the address, --endpoint, AWS_ENDPOINT_URL* and endpoint_url of the profile');
  }
};

// The spec's store with a write that also sends Cache-Control. The write holds only while the object is still the
// one the plan read, or is still missing. The reads, the listing and its paging stay the spec's.
export const openS3 = async (spec, address) => {
  const { bucket, prefix, endpoint, region, anonymous } = address;
  // The spec's store makes its own client from the same options, so what is checked here holds for its reads too.
  const client = new spec.aws.S3Client({
    requestChecksumCalculation: 'WHEN_REQUIRED',
    responseChecksumValidation: 'WHEN_REQUIRED',
    ...(region ? { region } : {}),
    ...(endpoint ? { endpoint, forcePathStyle: true } : {}),
  });
  if (!anonymous) await checkEndpoints(spec, client, address);
  const store = await spec.s3Store(`s3://${bucket}/${prefix}`, { endpoint, region, anonymous });
  return {
    ...store,
    write: async ({ path, body, etag }) => {
      try {
        await client.send(new spec.aws.PutObjectCommand({
          Bucket: bucket,
          Key: prefix ? `${prefix}/${path}` : path,
          Body: body,
          ContentType: contentTypeOf(path),
          CacheControl: 'no-cache',
          ...(etag ? { IfMatch: etag } : { IfNoneMatch: '*' }),
        }));
      } catch (e) {
        const status = e.$metadata?.httpStatusCode;
        if (status === 412 || status === 409) {
          throw new Error(`${path} changed after it was read. Another writer is at work, so run the tool again`);
        }
        if (status === 501) throw new Error(`the store refused a conditional write of ${path}, and the tool writes no other way`);
        throw e;
      }
      say(`uploaded ${path}`);
    },
  };
};

// The same store without the File Items that have no Parquet file. The planner then never adds a link to one, and a
// link that is already published stays with a warning. notes gets one line per Thing for each kind of file left out.
export const pairedStore = (spec, store, notes) => {
  const day = '/year=[0-9]{4}/month=(?:0[1-9]|1[0-2])/day=(?:0[1-9]|[12][0-9]|3[01])/';
  const dataFile = new RegExp(`${day}${spec.FILE_NAME}\\.(json|parquet)$`);
  const itemFile = (path) => dataFile.exec(path)?.[1] === 'json';
  const parquetOf = (path) => path.replace(/\.json$/, '.parquet');
  return {
    ...store,
    filesOf: async (folder) => {
      const files = await store.filesOf(folder);
      const paths = [...files.keys()];
      const data = paths.filter((path) => dataFile.test(path));
      const note = (left, why) => {
        if (left.length > 0) notes.push(`${folder} has ${left.length} ${why}, first ${left.sort()[0].slice(folder.length + 1)}`);
      };
      const alone = data.filter((path) => itemFile(path) && !files.has(parquetOf(path)));
      note(alone, 'File Items with no Parquet file. They are not linked');
      note(data.filter((path) => !itemFile(path) && !files.has(path.replace(/\.parquet$/, '.json'))),
        'Parquet files with no File Item. They stay in the store and only the glob finds them');
      note(paths.filter((path) => /\/day=[^/]*\//.test(path) && !dataFile.test(path)),
        'files with another name than data_HHMM or data_HHMM_NN. They are ignored');
      for (const path of alone) files.delete(path);
      return files;
    },
    // --drop reads a File Item directly before it takes out its link, so the pair is looked up the same way.
    read: async (path) => {
      const page = await store.read(path);
      return page && itemFile(path) && !await store.read(parquetOf(path)) ? undefined : page;
    },
  };
};

// What the spec's validators say about the documents of a plan. A joined root belongs to someone else, so the planner
// only notes what is wrong with it.
export const planErrors = (spec, writes, joined) => {
  const regs = spec.loadRegistries();
  const errors = [];
  for (const { path, body } of writes) {
    if (!path.endsWith('catalog.json') || (joined && path === 'catalog.json')) continue;
    const doc = JSON.parse(body.toString('utf8'));
    errors.push(...spec.validateDocument(path, doc, regs).errors.map((e) => `${path}, ${e}`));
    for (const [name, kind] of [['README.md', 'catalogReadme'], ['AGENTS.md', 'catalogAgents']]) {
      const page = writes.find((w) => w.path === join(dirname(path), name));
      if (page) errors.push(...spec.markdownErrors(kind, page.body.toString('utf8'), doc).map((e) => `${page.path}, ${e}`));
    }
  }
  return errors;
};

// The folder must be new, empty or an earlier output. Of an earlier output only the files its own plan names go.
const prepareOut = (out, address) => {
  const inside = (folder, path) => path === folder || path.startsWith(folder + sep);
  if (address.folder) {
    // The nearest folder that exists, with links resolved, since the output folder itself can be new.
    let parent = out;
    while (!existsSync(parent)) parent = dirname(parent);
    if (inside(realpathSync(address.folder), join(realpathSync(parent), relative(parent, out)))) {
      throw new UsageError('--out is inside the store. Give a folder outside of it');
    }
  }
  const planFile = join(out, PLAN_FILE);
  if (existsSync(planFile)) {
    const files = JSON.parse(readFileSync(planFile, 'utf8')).documents.map(({ path }) => resolve(out, path))
      .filter((file) => inside(out, file));
    // Every folder is checked before the first file goes, since one that is a link leads out of here.
    for (const file of files) {
      for (let folder = dirname(file); inside(out, folder) && folder !== out; folder = dirname(folder)) {
        if (lstatSync(folder, { throwIfNoEntry: false })?.isSymbolicLink()) throw new UsageError(`${folder} is a symlink`);
      }
    }
    for (const file of files) rmSync(file, { force: true });
    rmSync(planFile);
  } else if (existsSync(out) && (!statSync(out).isDirectory() || readdirSync(out).length > 0)) {
    throw new UsageError(`${out} is not empty and not an earlier output of this tool`);
  }
  mkdirSync(out, { recursive: true });
};

const optionsOf = (args) => {
  let parsed;
  try {
    parsed = parseArgs({
      args,
      allowPositionals: true,
      options: {
        host: { type: 'string' },
        out: { type: 'string' },
        upload: { type: 'boolean', default: false },
        endpoint: { type: 'string' },
        region: { type: 'string' },
        join: { type: 'boolean', default: false },
        drop: { type: 'string', multiple: true, default: [] },
        help: { type: 'boolean', short: 'h' },
      },
    });
  } catch (e) {
    throw new UsageError(e.message);
  }
  const { values, positionals } = parsed;
  if (values.help) return values;
  if (positionals.length !== 1) throw new UsageError('give one store');
  if (values.drop.some((id) => !/^[0-9a-f]{8}(-[0-9a-f]{4}){3}-[0-9a-f]{12}$/.test(id))) {
    throw new UsageError('--drop takes the lower case UUID of a Thing');
  }
  let host;
  if (values.host) {
    try {
      host = JSON.parse(readFileSync(values.host, 'utf8'));
    } catch (e) {
      throw new UsageError(`--host, ${e.message}`);
    }
    if (!['id', 'title', 'description'].every((k) => typeof host?.[k] === 'string' && host[k].trim())) {
      throw new UsageError('--host needs a JSON file with id, title and description');
    }
  }
  return { ...values, host, drop: new Set(values.drop), address: addressOf(positionals[0], values), out: resolve(values.out ?? DEFAULT_OUT) };
};

const run = async (checkout, options) => {
  const { address, out, host, upload } = options;
  const spec = await loadSpec(checkout);
  const base = address.folder ? spec.localStore(address.folder) : await openS3(spec, address);
  const left = [];
  const plan = await spec.planOf(pairedStore(spec, base, left), host, options);
  const { writes, unchanged, linked, notes, warnings, missing, invalid } = plan;
  for (const note of [...left, ...notes]) say(`note ${note}`);
  for (const warning of warnings) say(`warning ${warning}`);
  const errors = planErrors(spec, writes, options.join);
  if (errors.length > 0) {
    errors.forEach(complain);
    throw new Error('nothing was written, a document does not follow the profile');
  }

  prepareOut(out, address);
  await spec.applyPlan(spec.localStore(out), writes);
  const documents = writes.map(({ path, body, etag }) => ({
    path, bytes: body.length, sha256: createHash('sha256').update(body).digest('hex'), content_type: contentTypeOf(path), replaces: etag ?? null,
  }));
  // Created new, so it never goes through a symlink, and a second run in the same folder stops here.
  writeFileSync(join(out, PLAN_FILE), `${JSON.stringify({ documents }, null, 2)}\n`, { flag: 'wx' });
  for (const { path, bytes, content_type: type } of documents) say(`${upload ? 'will upload' : 'would upload'} ${path}, ${bytes} bytes, ${type}`);
  if (upload) await spec.applyPlan(base, writes);
  say(`${linked} Things linked, ${writes.length} files ${upload ? 'uploaded' : 'to upload'}, ${unchanged} unchanged`);
  say(`Local copy in ${out}`);
  if (!upload) say('Dry run, the store was not changed. Add --upload to change it.');
  if (missing) return 3;
  return invalid ? 4 : 0;
};

const main = async ([checkout, ...args]) => {
  try {
    const options = optionsOf(args);
    if (options.help) {
      console.log(usage);
      return 0;
    }
    return await run(checkout, options);
  } catch (e) {
    if (!(e instanceof UsageError)) {
      complain(`failed, ${e.message}`);
      return 1;
    }
    complain(e.message);
    console.error(usage);
    return 2;
  }
};

if (process.argv[1] === fileURLToPath(import.meta.url)) process.exitCode = await main(process.argv.slice(2));
