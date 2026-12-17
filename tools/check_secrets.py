"""Fail when git tracks, or is about to track, a local secret (issue #45, #258).

The app signing key lives only in secrets/ on the owner machine, see
docs/shared/development.md#local-app-signing. That directory is ignored, but an
ignore rule does not stop `git add -f`. This check reads three sources.

- The staged blobs in the git index, so a key that was staged and then
  deleted or replaced on disk still fails.
- The working tree copy of every tracked file that differs from the index,
  because `git commit -a` commits it without a separate add.
- Every untracked file that no ignore rule covers, because `git add -A` or
  `git add .` stages it.

Each one fails when

- its path is under secrets/, in any letter case, since the default macOS
  file system treats Secrets/ and secrets/ as one directory,
- it holds a PEM or PGP private key header, for any key type, or a PuTTY
  private key header,
- it is one raw DER private key, PKCS#1, SEC1, PKCS#8 (plain or encrypted)
  or PKCS#12, matched by its structure so a renamed file still fires, or
- its name ends in a binary key store extension such as .p12, .pfx, .p8,
  .pk8, .jks, .keystore, .ppk, .gpg, .kbx or .keytab. GnuPG and Kerberos
  stores have no stable header to match, so their name is the only signal.

Ignored files are never read. They cannot reach a commit without `git add -f`,
and that lands in the index, which is read.

It prints the offending path only, never file contents. Symlinks and gitlinks
are skipped, by their index mode for staged entries and on disk by O_NOFOLLOW
on every folder from the root and on the file, then the file type. A FIFO is
opened without blocking and skipped by its type.

Exit 0 when clean, 1 with one line per finding, 2 when git cannot list the
files. tools/lint.sh fails on anything but 0.

Usage:
  python tools/check_secrets.py [--root DIR]   # default the repository root
"""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import re
import stat
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
SECRETS_DIR = "secrets"
# Split so this file does not match its own pattern. It covers RSA, EC,
# ENCRYPTED, OPENSSH, plain PKCS#8 and PGP private keys.
PRIVATE_KEY_RE = re.compile(b"-----BEGIN (?:[A-Z0-9]+ )*" + b"PRIVATE" + b" KEY(?: BLOCK)?-----")
# PuTTY .ppk files start with this line, versions 2 and 3, any key type.
PUTTY_HEAD_RE = re.compile(b"\\A" + b"PuTTY-User-Key" + b"-File-[0-9]+:")
# Binary PKCS#12, PKCS#8 DER, Java, PuTTY, GnuPG and Kerberos key stores,
# matched by name in any case.
KEY_STORE_SUFFIXES = (".p12", ".pfx", ".p8", ".pk8", ".jks", ".keystore", ".ppk", ".gpg", ".kbx", ".keytab")
# Password based encryption OIDs of an EncryptedPrivateKeyInfo, DER content
# bytes. PKCS#5 (1.2.840.113549.1.5, PBES2 and PBES1) and PKCS#12 PBE
# (1.2.840.113549.1.12.1).
PBE_OID_PREFIXES = (bytes.fromhex("2a864886f70d0105"), bytes.fromhex("2a864886f70d010c01"))


def der_element(data: bytes, pos: int) -> tuple[int, int, int] | None:
    """(tag, content start, content end) of the DER element at pos, or None
    when it is not a single byte tag with a definite length inside data."""
    if pos + 2 > len(data) or data[pos] & 0x1F == 0x1F:
        return None
    tag, first = data[pos], data[pos + 1]
    start = pos + 2
    if first < 0x80:
        length = first
    else:
        count = first & 0x7F
        if count == 0 or count > 4 or start + count > len(data):
            return None
        length = int.from_bytes(data[start:start + count], "big")
        start += count
    end = start + length
    return (tag, start, end) if end <= len(data) else None


def is_der_private_key(data: bytes) -> bool:
    """True when data is exactly one DER SEQUENCE shaped like a private key.
    The whole file must be that one element, which random binaries and
    certificates do not match.

    - PKCS#1 RSA and DSA, version INTEGER 0 then an INTEGER, and multi-prime
      PKCS#1 RSA, version INTEGER 1 then the modulus INTEGER.
    - PKCS#8 PrivateKeyInfo, version INTEGER 0 or 1, the algorithm SEQUENCE,
      then the key OCTET STRING. Explicit ECParameters, which are public,
      also open with INTEGER 1 and a SEQUENCE but follow it with another
      SEQUENCE, so they do not match.
    - SEC1 EC, version INTEGER 1 then the key OCTET STRING.
    - PKCS#12 PFX, version INTEGER 3 then the content SEQUENCE.
    - PKCS#8 EncryptedPrivateKeyInfo, a SEQUENCE that opens with a PKCS#5 or
      PKCS#12 PBE OID, then the encrypted OCTET STRING.
    """
    outer = der_element(data, 0)
    if outer is None or outer[0] != 0x30 or outer[2] != len(data):
        return False
    first = der_element(data, outer[1])
    if first is None:
        return False
    following = der_element(data, first[2])
    if following is None:
        return False
    if first[0] == 0x02:
        version = data[first[1]:first[2]]
        if version in (b"\x00", b"\x01") and following[0] == 0x30:
            key = der_element(data, following[2])
            return key is not None and key[0] == 0x04
        return ((version in (b"\x00", b"\x01") and following[0] == 0x02)
                or (version == b"\x01" and following[0] == 0x04)
                or (version == b"\x03" and following[0] == 0x30))
    if first[0] == 0x30 and following[0] == 0x04:
        oid = der_element(data, first[1])
        return oid is not None and oid[0] == 0x06 and data[oid[1]:oid[2]].startswith(PBE_OID_PREFIXES)
    return False


def name_finding(name: str) -> str | None:
    folded = name.casefold()
    if folded == SECRETS_DIR or folded.startswith(SECRETS_DIR + "/"):
        return f"under {SECRETS_DIR}/"
    if folded.endswith(KEY_STORE_SUFFIXES):
        return "has a binary key store name"
    return None


def content_finding(data: bytes) -> str | None:
    if PRIVATE_KEY_RE.search(data) or PUTTY_HEAD_RE.match(data):
        return "holds a private key header"
    if is_der_private_key(data):
        return "is a DER private key"
    return None


def index_entries(root: Path) -> list[tuple[str, str, str]]:
    """(mode, blob id, path) for every entry in the git index of root.
    Raises OSError or CalledProcessError."""
    result = subprocess.run(["git", "-C", str(root), "ls-files", "--stage", "-z"], capture_output=True, check=True)
    entries = []
    for record in result.stdout.decode("utf-8", "surrogateescape").split("\0"):
        if record:
            meta, _, name = record.partition("\t")
            mode, blob, _stage = meta.split(" ")
            entries.append((mode, blob, name))
    return entries


def changed_paths(root: Path) -> tuple[list[str], list[str]]:
    """(tracked paths whose working tree copy differs from the index,
    untracked paths that no ignore rule covers). Raises OSError or
    CalledProcessError."""
    def listed(*flags: str) -> list[str]:
        out = subprocess.run(["git", "-C", str(root), "ls-files", "-z", *flags], capture_output=True,
                             check=True).stdout.decode("utf-8", "surrogateescape")
        return list(dict.fromkeys(name for name in out.split("\0") if name))
    return listed("--modified"), listed("--others", "--exclude-standard")


def read_on_disk(root: Path, name: str) -> bytes | None:
    """Bytes of a regular file at name below root, or None for a missing
    file, a symlink anywhere on the path or anything that is not a regular
    file. Each folder is opened from root with O_NOFOLLOW, so a folder that
    became a link is never read through, and the leaf opens with O_NONBLOCK,
    so a FIFO is refused by its type instead of blocking the open."""
    parts = name.split("/")
    try:
        fd = os.open(root, os.O_RDONLY | os.O_DIRECTORY)
    except OSError:
        return None
    try:
        for part in parts[:-1]:
            folder = os.open(part, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW, dir_fd=fd)
            os.close(fd)
            fd = folder
        leaf = os.open(parts[-1], os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK, dir_fd=fd)
    except OSError:
        return None
    finally:
        os.close(fd)
    fd = leaf
    if not stat.S_ISREG(os.fstat(fd).st_mode):
        os.close(fd)
        return None
    with os.fdopen(fd, "rb") as handle:
        return handle.read()


def read_blobs(root: Path, blobs: list[str]) -> dict[str, bytes]:
    """Blob contents by id from the object store, in one git process."""
    if not blobs:
        return {}
    request = "".join(f"{blob}\n" for blob in blobs).encode()
    out = subprocess.run(["git", "-C", str(root), "cat-file", "--batch"], input=request, capture_output=True,
                         check=True).stdout
    contents, pos = {}, 0
    for blob in blobs:
        end = out.index(b"\n", pos)
        header = out[pos:end].split(b" ")
        if len(header) != 3:
            raise subprocess.CalledProcessError(1, ["git", "cat-file"], stderr=f"blob {blob} missing".encode())
        size = int(header[2])
        contents[blob] = out[end + 1:end + 1 + size]
        pos = end + 1 + size + 1
    return contents


def findings(root: Path) -> list[str]:
    found = []
    regular = []
    for mode, blob, name in index_entries(root):
        reason = name_finding(name)
        if reason == f"under {SECRETS_DIR}/":
            found.append(f"{name}: tracked under {SECRETS_DIR}/")
        elif reason is not None:
            found.append(f"{name}: {reason}")
        # Regular files only. A symlink entry (120000) holds a target path and
        # a gitlink (160000) is another repository.
        elif mode in ("100644", "100755"):
            regular.append((blob, name))
    contents = read_blobs(root, sorted({blob for blob, _ in regular}))
    for blob, name in regular:
        reason = content_finding(contents[blob])
        if reason is not None:
            found.append(f"{name}: {reason}")
    modified, untracked = changed_paths(root)
    # A modified tracked path already had its name checked through the index.
    for name in modified:
        data = read_on_disk(root, name)
        reason = content_finding(data) if data is not None else None
        if reason is not None:
            found.append(f"{name}: {reason} in the working tree copy")
    for name in untracked:
        reason = name_finding(name)
        if reason is None:
            data = read_on_disk(root, name)
            reason = content_finding(data) if data is not None else None
        if reason is not None:
            found.append(f"{name}: untracked and not ignored, {reason}")
    # A conflicted path has one entry per stage. Report it once.
    return list(dict.fromkeys(found))


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--root", type=Path, default=ROOT, help="git checkout to check")
    try:
        args = parser.parse_args(argv)
    except SystemExit as error:
        return 0 if error.code == 0 else 2
    try:
        found = findings(args.root)
    except (OSError, subprocess.CalledProcessError) as error:
        print(f"check_secrets: cannot list tracked files in {args.root}, {error}", file=sys.stderr)
        return 2
    for line in found:
        print(line)
    if found:
        print(f"check_secrets: {len(found)} secret finding(s). Untrack them with git rm --cached, move untracked "
              "ones out of the checkout, and rotate any key that was ever pushed.", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
