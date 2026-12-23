"""Host gate for `pixi run upload-catalog`, tools/upload_catalog.mjs.

A small S3 server in this process holds the store. It lists 2 names a page,
enforces If-Match and If-None-Match and records every request, so the tests
see what went over the wire. The board files are the examples of the pinned
stac-opensensor checkout, and its own host documents are the expected bytes.
Nothing leaves this machine except the first fetch of that checkout.

Each case has its own server and folder, and the cases run side by side.
"""

from __future__ import annotations

from collections.abc import Callable
from concurrent.futures import ThreadPoolExecutor
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import threading
import traceback
from urllib.parse import parse_qs, unquote, urlsplit
from xml.sax.saxutils import escape

import stac_spec

ROOT = Path(__file__).resolve().parent.parent
SPEC = stac_spec.checkout()
SCRIPT = ROOT / "tools/upload_catalog.mjs"
PREFIX = "product/open/"
HOST_FILE = re.compile(r"^(thing=[^/]+/year=\d{4}/(month=\d\d/)?)?(catalog\.json|README\.md|AGENTS\.md)$")
THING = "3f2b9c1e-6a7d-4e58-9b1c-2d4f6a8e0c13"
MONTH = f"thing={THING}/year=2026/month=10"
SECRET = "not-a-real-secret-0123456789"  # noqa: S105, a fake for the fake server
KEY = "sck_not-a-real-key"

EXAMPLES = {p.relative_to(SPEC / "examples").as_posix(): p.read_bytes()
            for p in (SPEC / "examples").rglob("*") if p.is_file()}
HOST_DOCS = {name: body for name, body in EXAMPLES.items() if HOST_FILE.match(name)}


def board_files() -> dict[str, bytes]:
    """The examples as the boards leave them, each Item with a Parquet file."""
    files = {name: body for name, body in EXAMPLES.items() if not HOST_FILE.match(name) and name.startswith("thing=")}
    for name in [n for n in files if "/day=" in n]:
        files[name.replace(".json", ".parquet")] = b"PAR1"
    return files


class Store:
    """An S3 bucket named things with the files under PREFIX."""

    def __init__(self, files: dict[str, bytes]) -> None:
        self.objects = {PREFIX + name: body for name, body in files.items()}
        self.objects["product/other/secret.txt"] = b"outside of the prefix"
        self.headers: dict[str, dict[str, str]] = {}
        self.log: list[tuple[str, str, bool]] = []
        self.before_put: Callable[[str], None] = lambda key: None
        self.conditional = True
        store = self

        class Handler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, *arguments: object) -> None:
                pass

            def answer(self, status: int, body: bytes = b"", etag: str | None = None) -> None:
                self.send_response(status)
                self.send_header("Content-Length", str(len(body)))
                if etag:
                    self.send_header("ETag", etag)
                self.end_headers()
                self.wfile.write(body)

            def error(self, status: int, code: str) -> None:
                self.answer(status, f"<Error><Code>{code}</Code><Message>{code}</Message></Error>".encode())

            def do_GET(self) -> None:
                url = urlsplit(self.path)
                key = unquote(url.path).removeprefix("/things").removeprefix("/")
                store.log.append(("GET" if key else "LIST", key, "Authorization" in self.headers))
                if not key:
                    self.answer(200, store.page({k: v[0] for k, v in parse_qs(url.query).items()}))
                elif key in store.objects:
                    self.answer(200, store.objects[key], store.etag(key))
                else:
                    self.error(404, "NoSuchKey")

            def do_PUT(self) -> None:
                key = unquote(urlsplit(self.path).path).removeprefix("/things/")
                body = self.rfile.read(int(self.headers["Content-Length"]))
                store.log.append(("PUT", key, "Authorization" in self.headers))
                store.before_put(key)
                if not store.conditional:
                    self.error(501, "NotImplemented")
                    return
                match, none = self.headers.get("If-Match"), self.headers.get("If-None-Match")
                now = store.etag(key) if key in store.objects else None
                if (none == "*" and now) or (match and match != now) or not (none or match):
                    self.error(412, "PreconditionFailed")
                    return
                store.objects[key] = body
                store.headers[key] = {name.lower(): value for name, value in self.headers.items()}
                self.answer(200, etag=store.etag(key))

            def do_POST(self) -> None:
                """An STS that trades the fake web identity key, as source.coop does."""
                body = self.rfile.read(int(self.headers["Content-Length"])).decode()
                store.log.append(("STS", self.path, f"WebIdentityToken={KEY}" in body))
                tag = "AssumeRoleWithWebIdentity"
                self.answer(200, (f"<{tag}Response><{tag}Result><Credentials><AccessKeyId>test</AccessKeyId>"
                                  f"<SecretAccessKey>{SECRET}</SecretAccessKey><SessionToken>token</SessionToken>"
                                  "<Expiration>2099-01-01T00:00:00Z</Expiration></Credentials>"
                                  f"</{tag}Result></{tag}Response>").encode())

            def do_DELETE(self) -> None:
                store.log.append(("DELETE", self.path, True))
                self.error(403, "AccessDenied")

        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.url = f"http://127.0.0.1:{self.server.server_port}/things/{PREFIX}"
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def etag(self, key: str) -> str:
        return f'"{hashlib.md5(self.objects[key], usedforsecurity=False).hexdigest()}"'

    def page(self, query: dict[str, str]) -> bytes:
        prefix, delimiter = query.get("prefix", ""), query.get("delimiter")
        entries: dict[str, str] = {}
        for key in sorted(k for k in self.objects if k.startswith(prefix)):
            rest = key[len(prefix):]
            if delimiter and delimiter in rest:
                folder = prefix + rest.split(delimiter)[0] + delimiter
                entries[folder] = f"<CommonPrefixes><Prefix>{escape(folder)}</Prefix></CommonPrefixes>"
            else:
                entries[key] = f"<Contents><Key>{escape(key)}</Key><ETag>{escape(self.etag(key))}</ETag><Size>1</Size></Contents>"
        names = [n for n in entries if n > query.get("continuation-token", "")]
        shown, more = names[:2], len(names) > 2
        token = f"<NextContinuationToken>{escape(shown[-1])}</NextContinuationToken>" if more else ""
        return (f"<ListBucketResult><IsTruncated>{str(more).lower()}</IsTruncated>{token}"
                + "".join(entries[n] for n in shown) + "</ListBucketResult>").encode()

    def asked(self, method: str) -> list[str]:
        return [key.removeprefix(PREFIX) for verb, key, _ in self.log if verb == method]

    def docs(self) -> dict[str, bytes]:
        names = {key: key.removeprefix(PREFIX) for key in self.objects if key.startswith(PREFIX)}
        return {name: self.objects[key] for key, name in names.items() if HOST_FILE.match(name)}


def environment() -> dict[str, str]:
    """No credentials of the user, only fake ones, as the AWS chain reads them."""
    kept = {k: v for k, v in os.environ.items() if not k.startswith("AWS_") and k != "INIT_CWD"}
    return kept | {"AWS_ACCESS_KEY_ID": "test", "AWS_SECRET_ACCESS_KEY": SECRET, "AWS_REGION": "us-east-1",
                   "AWS_EC2_METADATA_DISABLED": "true", "AWS_CONFIG_FILE": os.devnull,
                   "AWS_SHARED_CREDENTIALS_FILE": os.devnull}


def tool(store: str, *arguments: str, out: Path, code: int = 0, host: bool = True,
         env: dict[str, str] | None = None, spec: Path = SPEC) -> str:
    command = ["node", str(SCRIPT), str(spec), store, "--out", str(out), *arguments]
    if host:
        command += ["--host", str(SPEC / "fixtures/host.json")]
    result = subprocess.run(command, capture_output=True, text=True, env=env or environment(), check=False, timeout=60)
    text = result.stdout + result.stderr
    assert result.returncode == code, f"exit {result.returncode}, not {code}\n{text}"
    assert SECRET not in text and KEY not in text, "a secret is in the output"
    return text


def tree(folder: Path) -> dict[str, bytes]:
    return {p.relative_to(folder).as_posix(): p.read_bytes() for p in folder.rglob("*") if p.is_file()}


def output(folder: Path) -> dict[str, bytes]:
    return {name: body for name, body in tree(folder).items() if name != "upload-catalog-plan.json"}


def hrefs(catalog: bytes, rel: str) -> list[str]:
    return [link["href"] for link in json.loads(catalog)["links"] if link["rel"] == rel]


def test_dry_run_changes_nothing_and_pages(tmp: Path) -> None:
    store = Store(board_files())
    before = dict(store.objects)
    text = tool(store.url, out=tmp / "out")
    assert output(tmp / "out") == HOST_DOCS, "the output is not the examples of the spec, byte for byte"
    assert store.objects == before and not store.asked("PUT") and not store.asked("DELETE")
    assert not any(signed for _, _, signed in store.log), "a public read carried credentials"
    assert len(store.asked("LIST")) > 6, "the listing was not paged"
    assert not [k for k in store.asked("GET") if "/day=" in k], "an Item or a Parquet file was read"
    assert "Dry run" in text and "3 Things linked" in text
    first = tree(tmp / "out")
    tool(store.url, out=tmp / "out")
    assert tree(tmp / "out") == first, "the same store gave other bytes"
    # The validator of the spec on every Catalog, as its own command.
    catalogs = [str(p) for p in (tmp / "out").rglob("catalog.json")]
    subprocess.run(["node", str(SPEC / "scripts/validate.mjs"), *catalogs], check=True, capture_output=True, timeout=60)


def test_upload_then_an_unchanged_rerun(tmp: Path) -> None:
    store = Store(board_files())
    text = tool(store.url, "--upload", out=tmp / "out")
    assert store.docs() == HOST_DOCS
    puts = store.asked("PUT")
    assert sorted(puts) == sorted(HOST_DOCS) and not store.asked("DELETE")
    assert puts[-1] == "catalog.json", "the root was not written last"
    assert puts.index(f"{MONTH}/catalog.json") < puts.index(f"thing={THING}/year=2026/catalog.json")
    assert text.rindex("will upload") < text.index("uploaded "), "the list did not come before the first write"
    for name in puts:
        sent = store.headers[PREFIX + name]
        kind = "application/json" if name.endswith(".json") else "text/markdown; charset=utf-8"
        assert (sent["content-type"], sent["cache-control"], sent["if-none-match"]) == (kind, "no-cache", "*"), sent
        assert "authorization" in sent
    store.log.clear()
    text = tool(store.url, "--upload", out=tmp / "out", host=False)
    assert "0 files uploaded, 21 unchanged" in text and not store.asked("PUT") and not output(tmp / "out")
    assert not [k for k in store.asked("GET") if "/month=" in k], "a month that did not change was read"


def test_only_pairs_with_a_slot_name_are_linked(tmp: Path) -> None:
    files = board_files()
    files |= {f"{MONTH}/day=24/{name}": b"{}" for name in (
        "data_1300_02.json", "data_1300_02.parquet",  # a second file of the window
        "data_1400.json",  # no Parquet file
        "data_1500.parquet",  # no Item
        "data_1300_1a2b3c4d_000001.json", "data_1300_1a2b3c4d_000001.parquet",  # the old name form
        "data_1307.json", "data_1307.parquet", "data_1300_01.json", "data_1300_01.parquet")}
    text = tool(Store(files).url, out=tmp / "out")
    month = output(tmp / "out")[f"{MONTH}/catalog.json"]
    assert hrefs(month, "item") == ["./day=24/data_1300.json", "./day=24/data_1300_02.json"]
    assert "1 File Items with no Parquet file. They are not linked, first year=2026/month=10/day=24/data_1400.json" in text
    assert "1 Parquet files with no File Item" in text and "6 files with another name" in text


def test_a_new_year_and_only_the_month_that_changed(tmp: Path) -> None:
    files = board_files()
    name = f"thing={THING}/collection.json"
    collection = json.loads(files[name])
    child = next(link for link in collection["links"] if link["rel"] == "child")
    at = collection["links"].index(child) + 1
    collection["links"].insert(at, json.loads(json.dumps(child).replace("2026", "2027")))
    collection["updated"] = "2027-01-01T00:15:00Z"
    files[name] = json.dumps(collection).encode()
    december, january = (f"thing={THING}/year={part}" for part in ("2026/month=12/day=31/data_2345", "2027/month=01/day=01/data_0000"))
    files |= {f"{path}.{kind}": b"{}" for path in (december, january) for kind in ("json", "parquet")}
    store = Store(files)
    tool(store.url, "--upload", out=tmp / "out")
    docs = store.docs()
    assert hrefs(docs[f"thing={THING}/year=2026/catalog.json"], "child") == ["./month=10/catalog.json", "./month=12/catalog.json"]
    assert hrefs(docs[f"thing={THING}/year=2027/catalog.json"], "child") == ["./month=01/catalog.json"]
    assert hrefs(docs[f"thing={THING}/year=2027/month=01/catalog.json"], "item") == ["./day=01/data_0000.json"]
    assert not any("/day=" in path for path in docs), "a day Catalog was written"
    store.objects |= {f"{PREFIX}thing={THING}/year=2027/month=01/day=01/data_0015.{kind}": b"{}" for kind in ("json", "parquet")}
    store.log.clear()
    tool(store.url, "--upload", out=tmp / "out")
    folder = f"thing={THING}/year=2027/month=01"
    assert sorted(store.asked("PUT")) == [f"{folder}/README.md", f"{folder}/catalog.json"]
    assert {k.rsplit("/", 1)[0] for k in store.asked("GET") if "/month=" in k} == {folder}


def test_things_without_a_collection(tmp: Path) -> None:
    files = {k: v for k, v in board_files().items() if not k.endswith("collection.json")}
    store = Store(files)
    text = tool(store.url, "--upload", out=tmp / "out")
    assert sorted(store.docs()) == ["AGENTS.md", "README.md", "catalog.json"]
    assert not hrefs(store.docs()["catalog.json"], "child"), "the root has a dead link"
    for thing in {k.split("/")[0] for k in files}:
        assert f"{thing} has 1 File Items and no collection.json. It is not linked" in text
        assert thing.removeprefix("thing=") in store.docs()["README.md"].decode()
    # Its board uploads the Collection later, and the next run links the Thing.
    name = f"thing={THING}/collection.json"
    store.objects[PREFIX + name] = EXAMPLES[name]
    tool(store.url, "--upload", out=tmp / "out")
    assert hrefs(store.docs()["catalog.json"], "child") == [f"./{name}"]
    # A Collection that breaks the profile is not linked either, and the run says so with its exit code.
    other = "thing=7c1e4b9a-3d52-4f86-a0b7-e9d2c5f81a46"
    store.objects[f"{PREFIX}{other}/collection.json"] = b'{"type": "Collection"}'
    assert f"warning {other}" in tool(store.url, out=tmp / "out", code=4)


def test_another_writer_is_never_overwritten(tmp: Path) -> None:
    # A root that appears between the read and the write, then one that changes.
    store = Store(board_files())
    theirs = b'{"theirs": true}'

    def race(key: str) -> None:
        if key == f"{PREFIX}catalog.json":
            store.objects[key] = theirs

    store.before_put = race
    assert "Another writer is at work" in tool(store.url, "--upload", out=tmp / "out", code=1)
    assert store.docs()["catalog.json"] == theirs
    store.objects[f"{PREFIX}catalog.json"] = HOST_DOCS["catalog.json"].replace(b"OpenSensor Space", b"Old title")
    collection = json.loads(EXAMPLES[f"thing={THING}/collection.json"])
    store.objects[f"{PREFIX}thing={THING}/collection.json"] = json.dumps(collection | {"title": "New title"}).encode()
    assert "Another writer is at work" in tool(store.url, "--upload", out=tmp / "out", code=1)
    assert store.docs()["catalog.json"] == theirs


def test_a_source_coop_key_goes_only_to_its_own_sts(tmp: Path) -> None:
    store = Store(board_files())
    (tmp / "key").write_text(f"{KEY}\n")
    env = {k: v for k, v in environment().items() if k not in ("AWS_ACCESS_KEY_ID", "AWS_SECRET_ACCESS_KEY")}
    env |= {"AWS_ENDPOINT_URL_STS": f"{store.url.split('/things')[0]}/.sts", "AWS_ROLE_ARN": "arn:aws:iam::a--b:role/FullAccess",
            "AWS_WEB_IDENTITY_TOKEN_FILE": str(tmp / "key")}
    tool(store.url, "--upload", out=tmp / "out", env=env)
    assert store.docs() == HOST_DOCS
    traded = [(path, had_key) for verb, path, had_key in store.log if verb == "STS"]
    assert traded and all(path.startswith("/.sts") and had_key for path, had_key in traded), traded


# Each place the AWS SDK takes an address from, as (what to type, more variables, the AWS config file). {url} is the
# address under test and {good} the one of the fake server.
STATIC = f"aws_access_key_id = test\naws_secret_access_key = {SECRET}\n"
WEB = "role_arn = arn:aws:iam::a--b:role/FullAccess\nweb_identity_token_file = {key}\n"
S3 = ("s3://things/product/open",)
SOURCES: dict[str, tuple[tuple[str, ...], dict[str, str], str]] = {
    "typed address": (("{url}/things/product/open",), {}, ""),
    "--endpoint": ((*S3, "--endpoint", "{url}"), {}, ""),
    "AWS_ENDPOINT_URL": (S3, {"AWS_ENDPOINT_URL": "{url}"}, ""),
    "AWS_ENDPOINT_URL_S3": (S3, {"AWS_ENDPOINT_URL_S3": "{url}"}, ""),
    "AWS_ENDPOINT_URL_STS": (("{good}/things/product/open",), {"AWS_ENDPOINT_URL_STS": "{url}"}, WEB),
    "profile endpoint_url": (S3, {}, STATIC + "endpoint_url = {url}\n"),
    "profile services s3": (S3, {}, STATIC + "services = mine\n[services mine]\ns3 =\n  endpoint_url = {url}\n"),
    "profile services sts": (("{good}/things/product/open",), {},
                             WEB + "services = mine\n[services mine]\nsts =\n  endpoint_url = {url}\n"),
}


def test_no_credential_over_http_to_another_host(tmp: Path) -> None:
    (tmp / "key").write_text(KEY)

    def check(case: tuple[int, str]) -> None:
        number, source = case
        typed, variables, profile = SOURCES[source]
        store = Store(board_files())
        good = store.url.split("/things")[0]
        out = tmp / str(number)
        # The good address first, which proves that the source is used. foo.localhost is the same server by a name
        # that is neither localhost nor an address, and a request there would reach it.
        for url, code in ((good, 0), (good.replace("127.0.0.1", "foo.localhost"), 2)):
            words = {"url": url, "good": good, "key": str(tmp / "key")}
            env = environment() | {name: value.format(**words) for name, value in variables.items()}
            if profile:
                config = tmp / f"{number}.config"
                config.write_text("[profile test]\nregion = us-east-1\n" + profile.format(**words))
                env = {k: v for k, v in env.items() if k not in ("AWS_ACCESS_KEY_ID", "AWS_SECRET_ACCESS_KEY")}
                env |= {"AWS_PROFILE": "test", "AWS_CONFIG_FILE": str(config)}
            store.log.clear()
            text = tool(*(word.format(**words) for word in typed), "--upload", out=out, code=code, env=env)
            if code == 0:
                assert store.docs() == HOST_DOCS, source
                if profile.startswith(WEB):
                    assert [had_key for verb, _, had_key in store.log if verb == "STS"], f"{source} did not reach the STS"
            else:
                assert "credentials go over https" in text and not store.log, f"{source} {store.log}"

    with ThreadPoolExecutor(3) as pool:
        list(pool.map(check, enumerate(SOURCES)))


def changed_spec(folder: Path, name: str, old: str, new: str) -> Path:
    """The pinned checkout with one text of one script replaced, to reach a guard no store can reach."""
    folder.mkdir()
    for entry in SPEC.iterdir():
        if entry.name != "scripts":
            (folder / entry.name).symlink_to(entry)
    (folder / "scripts").mkdir()
    for script in (SPEC / "scripts").iterdir():
        text = script.read_text()
        if script.name == name:
            assert text.count(old) == 1, f"{name} has {old!r} {text.count(old)} times"
            text = text.replace(old, new)
        (folder / "scripts" / script.name).write_text(text)
    return folder


APPLY = "export const applyPlan = async (store, writes) => {"


def test_a_document_that_breaks_the_profile_stops_the_run(tmp: Path) -> None:
    store = Store(board_files())
    spec = changed_spec(tmp / "spec", "portolan.mjs", "title: itemTitle(path),", "title: '',")
    text = tool(store.url, "--upload", out=tmp / "out", code=1, spec=spec)
    assert "has no title" in text and "nothing was written" in text
    assert not store.asked("PUT") and not (tmp / "out").exists()


def test_the_upload_itself_goes_through_the_name_check(tmp: Path) -> None:
    # The local copy is the first call and passes. The second is the upload, and it must be refused by the same function.
    store = Store(board_files())
    spec = changed_spec(tmp / "spec", "catalog-host.mjs", APPLY,
                        f"let calls = 0;\n{APPLY}\n  calls += 1;\n  if (calls === 2) throw new Error('refused by the name check');")
    assert "refused by the name check" in tool(store.url, "--upload", out=tmp / "out", code=1, spec=spec)
    assert output(tmp / "out") == HOST_DOCS and not store.asked("PUT")


def test_the_plan_file_is_never_written_through_a_link(tmp: Path) -> None:
    store = Store(board_files())
    mine, plan = tmp / "mine.txt", tmp / "out/upload-catalog-plan.json"
    mine.write_text("keep")
    link = f"(await import('node:fs')).symlinkSync({json.dumps(str(mine))}, {json.dumps(str(plan))});"
    spec = changed_spec(tmp / "spec", "catalog-host.mjs", APPLY, f"{APPLY}\n  {link}")
    assert "EEXIST" in tool(store.url, "--upload", out=tmp / "out", code=1, spec=spec)
    assert mine.read_text() == "keep" and not store.asked("PUT")


def test_a_store_that_refuses_conditional_writes(tmp: Path) -> None:
    store = Store(board_files())
    store.conditional = False
    assert "the store refused a conditional write" in tool(store.url, "--upload", out=tmp / "out", code=1)
    assert not store.docs() and len(store.asked("PUT")) == 1


def test_remote_text_cannot_control_the_terminal(tmp: Path) -> None:
    files = board_files()
    name = f"thing={THING}/collection.json"
    trick = "x\x1b[2K\r\nwould upload fake.json\u009b1m\u202e\u2028"
    files[name] = json.dumps(json.loads(files[name]) | {"id": trick}).encode()
    files[f"{MONTH}/day=24/\u202eodd\u009b.txt"] = b""
    text = tool(Store(files).url, out=tmp / "out", code=4)
    assert "\\u{1b}[2K\\u{d}\\u{a}would upload fake.json" in text and "\\u{202e}odd" in text
    assert not set(text) & set("\x1b\r\u009b\u202e\u2028") and "\nwould upload fake.json" not in text


def test_device_names_are_refused(tmp: Path) -> None:
    store = Store(board_files())
    before = dict(store.objects)
    code = """
const [script, checkout, url, path] = process.argv.slice(1);
const tool = await import(script);
const spec = await tool.loadSpec(checkout);
const store = await tool.openS3(spec, tool.addressOf(url, { upload: true }));
const good = { path: 'README.md', body: Buffer.from('x') };
await spec.applyPlan(store, [good, { path, body: Buffer.from('x') }]);
"""
    thing = f"thing={THING}"
    names = [f"{thing}/collection.json", f"{thing}/README.md", f"{thing}/AGENTS.md", f"{thing}/thumbnail.png",
             f"{MONTH}/day=24/data_1300.parquet", f"{MONTH}/day=24/data_1300.json", f"{MONTH}/day=24/catalog.json",
             "../catalog.json"]

    def refused(name: str) -> None:
        result = subprocess.run(["node", "--input-type=module", "-e", code, SCRIPT.as_uri(), str(SPEC), store.url, name],
                                capture_output=True, text=True, env=environment(), check=False, timeout=60)
        assert result.returncode != 0 and "is not a catalog host file" in result.stderr, f"{name} {result.stderr}"

    for name in names:
        refused(name)
    assert store.objects == before and not store.asked("PUT"), "a refused plan wrote something"


def test_a_lost_parquet_keeps_its_link_until_drop(tmp: Path) -> None:
    store = Store(board_files())
    tool(store.url, "--upload", out=tmp / "out")
    del store.objects[f"{PREFIX}{MONTH}/day=24/data_1300.parquet"]
    store.log.clear()
    assert f"--drop {THING}" in tool(store.url, "--upload", out=tmp / "out", code=3)
    assert not store.asked("PUT")
    tool(store.url, "--upload", "--drop", THING, out=tmp / "out")
    assert not hrefs(store.docs()[f"thing={THING}/year=2026/catalog.json"], "child")


def test_a_local_folder(tmp: Path) -> None:
    folder = tmp / "store"
    for name, body in board_files().items():
        (folder / name).parent.mkdir(parents=True, exist_ok=True)
        (folder / name).write_bytes(body)
    before = tree(folder)
    tool(str(folder), out=tmp / "out")
    assert output(tmp / "out") == HOST_DOCS and tree(folder) == before
    assert "inside the store" in tool(str(folder), out=folder / "out", code=2)
    assert "needs an object store" in tool(str(folder), "--upload", out=tmp / "out", code=2)
    assert tree(folder) == before


def test_an_old_output_never_deletes_through_a_link(tmp: Path) -> None:
    store = Store(board_files())
    out = tmp / "out"
    tool(store.url, out=out)
    (out / MONTH).rename(tmp / "elsewhere")
    (out / MONTH).symlink_to(tmp / "elsewhere")
    before, kept = tree(tmp / "elsewhere"), (out / "README.md").read_bytes()
    assert "is a symlink" in tool(store.url, out=out, code=2)
    assert tree(tmp / "elsewhere") == before and (out / "README.md").read_bytes() == kept


def test_usage(tmp: Path) -> None:
    mine = tmp / "mine"
    mine.mkdir()
    (mine / "notes.txt").write_text("keep")
    store = Store(board_files())
    assert "not an earlier output" in tool(store.url, out=mine, code=2)
    assert tree(mine) == {"notes.txt": b"keep"}
    for address in ("https://user:hidden@example.org/b/p", "https://example.org/b/p?X-Amz-Signature=hidden"):
        text = tool(address, out=tmp / "out", code=2)
        assert "hidden" not in text and "an address has no user" in text
    assert "above the thing= folders" in tool(f"{store.url}thing={THING}/", out=tmp / "out", code=2)
    # Hosts that only look like a private address or like this computer.
    for host in ("192.0.2.7:9000", "10.0.0.1.example.org", "172.32.0.1", "localhost.example.org"):
        assert "credentials go over https" in tool("s3://b/p", "--endpoint", f"http://{host}", out=tmp / "out", code=2)
    assert "s3://bucket/prefix" in tool("https://b.s3.us-west-2.amazonaws.com/p", out=tmp / "out", code=2)
    assert "Give its id, title and description with --host" in tool(store.url, out=tmp / "out", code=1, host=False)
    assert not (tmp / "out").exists() and not store.asked("PUT")


def run(test: Callable[[Path], None]) -> str | None:
    with tempfile.TemporaryDirectory(prefix="os-upload-catalog-") as temporary:
        try:
            test(Path(temporary))
        except Exception:  # noqa: BLE001, every failure is reported by name
            return traceback.format_exc()
    return None


def main() -> None:
    tests = [value for name, value in globals().items() if name.startswith("test_") and callable(value)]
    with ThreadPoolExecutor(4) as pool:
        results = list(pool.map(run, tests))
    for test, failure in zip(tests, results, strict=True):
        print(f"{'FAIL' if failure else 'PASS'} {test.__name__}{f'\n{failure}' if failure else ''}")
    if any(results):
        sys.exit(1)


if __name__ == "__main__":
    main()
