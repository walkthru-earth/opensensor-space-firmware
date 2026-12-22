"""Host gate for the copies of outside contracts (tools/contract_copies.json).

The checkout must pass, and each broken copy of it must fail with its own
message. Run with `pixi run contract-copies-test`.
"""

from __future__ import annotations

import json
from pathlib import Path
import shutil
import tempfile

import check_contract_copies as gate

STAC = "tools/stac_opensensor"


def scratch(directory: Path) -> Path:
    """The files the check reads, copied out of the checkout."""
    root = directory / "repo"
    names = {gate.MANIFEST.as_posix()}
    for source in gate.load(gate.ROOT)["sources"]:
        names |= {f"{source['folder']}/{name}" for name in source["files"]}
        names |= set(source["named_in"])
        names |= {other for entry in source["files"].values() for other in entry.get("same_as", [])}
    for name in names:
        (root / name).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(gate.ROOT / name, root / name)
    return root


def append(name: str):
    def edit(root: Path) -> None:
        with (root / name).open("a") as out:
            out.write("\n")
    return edit


def old_commit(root: Path) -> None:
    path = root / gate.MANIFEST
    manifest = json.loads(path.read_text())
    manifest["sources"][0]["commit"] = "0" * 40
    path.write_text(json.dumps(manifest))


def main() -> None:
    require_none = gate.problems(gate.ROOT)
    if require_none:
        raise SystemExit("\n".join(require_none))
    mutations = {
        "a changed copy": (append(f"{STAC}/v0.1.0/template.json"), "listed as"),
        "a missing copy": (lambda r: (r / STAC / "v0.1.0/schema.json").unlink(), "is missing"),
        "an extra file": (lambda r: (r / STAC / "new.json").write_text("{}"), "is not listed"),
        "links at another commit": (old_commit, "links to"),
        "a notice with another commit": (old_commit, "THIRD_PARTY_NOTICES.md does not name"),
        "a changed STAC fixture": (append("tools/fixtures/stac/json-schema/profile.json"), "differs from"),
    }
    for name, (edit, message) in mutations.items():
        with tempfile.TemporaryDirectory(prefix="os-contract-copies-") as temporary:
            root = scratch(Path(temporary))
            if gate.problems(root):
                raise SystemExit("the unedited copy of the checkout fails")
            edit(root)
            if not any(message in problem for problem in gate.problems(root)):
                raise SystemExit(f"{name} passes")
            print(f"PASS rejects {name}")
    print("contract-copies-test: passed")


if __name__ == "__main__":
    main()
