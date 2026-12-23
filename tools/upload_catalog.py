"""Write the catalog documents a computer owns, `pixi run upload-catalog`.

A board uploads its Parquet files, File Items and Thing Collection and never
reads the store. This tool lists the store and writes what links them, the root
catalog.json, README.md and AGENTS.md and the same three files for each year
and month of a Thing. The default writes them into a local folder and changes
nothing online. docs/shared/development.md says how to run it.

The rules are the catalog host job of stac-opensensor. This file only fetches
that repository at the commit in tools/contract_copies.json, then
tools/upload_catalog.mjs runs its planner.
"""

from __future__ import annotations

import os
from pathlib import Path
import sys

import stac_spec

if __name__ == "__main__":
    script = Path(__file__).resolve().with_suffix(".mjs")
    # Pixi starts a task in the repository root. A path means the folder the user typed it in.
    os.chdir(os.environ.get("INIT_CWD") or os.getcwd())
    os.execvp("node", ["node", str(script), str(stac_spec.checkout()), *sys.argv[1:]])
