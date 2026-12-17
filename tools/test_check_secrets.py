"""Host tests for check_secrets.py and the way tools/lint.sh reads its exit code.

Every repository here is a throwaway git index in a temp dir. The real
secrets/ directory is never touched.
"""

from __future__ import annotations

import contextlib
import io
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import tempfile

import check_secrets as cs

# Built from parts so this file does not trip the check it tests.
HEADERS = [f"-----BEGIN {kind}PRIVATE KEY-----" for kind in ("", "RSA ", "EC ", "ENCRYPTED ", "OPENSSH ")]
HEADERS.append("-----BEGIN PGP " + "PRIVATE KEY BLOCK-----")
QUIET = [
    "-----BEGIN PUBLIC KEY-----\n",
    "-----BEGIN CERTIFICATE-----\n",
    "PRIVATE KEY without the dashes\n",
    "-----BEGIN (?:[A-Z0-9]+ )*PRIVATE KEY-----\n",
    "-----BEGIN PGP PUBLIC KEY BLOCK-----\n",
]


def git(repo: Path, *args: str) -> None:
    subprocess.run(["git", "-C", str(repo), *args], check=True, capture_output=True)


def add_blob(repo: Path, data: bytes) -> str:
    """Write data to the object store of repo and return its blob id."""
    return subprocess.run(["git", "-C", str(repo), "hash-object", "-w", "--stdin"], input=data, check=True,
                          capture_output=True).stdout.decode().strip()


def run(args: list[str]) -> tuple[int, str, str]:
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        code = cs.main(args)
    return code, out.getvalue(), err.getvalue()


def fresh_repo(root: Path, name: str) -> Path:
    repo = root / name
    repo.mkdir()
    git(repo, "init", "-q")
    (repo / "README.md").write_text("clean\n")
    git(repo, "add", "README.md")
    return repo


def check_findings(root: Path) -> None:
    repo = fresh_repo(root, "findings")
    assert cs.findings(repo) == []
    assert run(["--root", str(repo)])[0] == 0

    for index, header in enumerate(HEADERS):
        name = f"leak{index}.txt"
        body = f"x\n{header}\nSECRETBODY{index}\n"
        (repo / name).write_text(body)
        git(repo, "add", name)
        code, out, err = run(["--root", str(repo)])
        assert code == 1 and f"{name}: holds a private key header" in out, (header, out)
        # Paths only. The file body never reaches the output.
        assert "SECRETBODY" not in out + err and "BEGIN" not in out + err, (out, err)
        git(repo, "rm", "-q", "--cached", name)
        (repo / name).unlink()

    for index, body in enumerate(QUIET):
        name = f"quiet{index}.txt"
        (repo / name).write_text(body)
        git(repo, "add", name)
    assert cs.findings(repo) == [], cs.findings(repo)

    # A header in a binary file still fires.
    (repo / "blob.bin").write_bytes(b"\x00\xff" + HEADERS[1].encode() + b"\x00")
    git(repo, "add", "blob.bin")
    assert cs.findings(repo) == ["blob.bin: holds a private key header"]
    git(repo, "rm", "-q", "--cached", "blob.bin")
    # Unstaged, it is still an untracked file that git add -A would take.
    assert cs.findings(repo) == ["blob.bin: untracked and not ignored, holds a private key header"]
    (repo / "blob.bin").unlink()

    # Anything tracked under secrets/ fires, even a harmless file, and even
    # when it was force added past the ignore rule.
    (repo / ".gitignore").write_text("/secrets/\n")
    (repo / "secrets").mkdir()
    (repo / "secrets" / "notes.txt").write_text("nothing\n")
    git(repo, "add", "-f", "secrets/notes.txt")
    assert cs.findings(repo) == ["secrets/notes.txt: tracked under secrets/"]
    git(repo, "rm", "-q", "--cached", "secrets/notes.txt")
    assert cs.findings(repo) == []
    # Secrets/ and secrets/ are one directory on the default macOS file
    # system, so any letter case fires (#45). The index entries are added by
    # name, so the test runs the same on a case sensitive file system.
    blob = add_blob(repo, b"nothing\n")
    for name in ("Secrets/notes.txt", "SECRETS", "sEcReTs/a/b.txt"):
        git(repo, "update-index", "--add", "--cacheinfo", f"100644,{blob},{name}")
        assert cs.findings(repo) == [f"{name}: tracked under secrets/"], (name, cs.findings(repo))
        git(repo, "rm", "-q", "--cached", name)
    assert cs.findings(repo) == []
    # Binary key stores have no header, so their name fires, in any case.
    blob = add_blob(repo, b"\x30\x82\x01\x00")
    for name in ("release.p12", "keys/owner.PFX", "a.p8", "a.pk8", "app.jks", "app.keystore", "id.ppk",
                 "secring.GPG", "pubring.kbx", "host.keytab"):
        git(repo, "update-index", "--add", "--cacheinfo", f"100644,{blob},{name}")
        assert cs.findings(repo) == [f"{name}: has a binary key store name"], (name, cs.findings(repo))
        git(repo, "rm", "-q", "--cached", name)
    for name in ("notes.p12.md", "p12", "keystore.txt"):
        (repo / name).write_text("not a key store\n")
        git(repo, "add", name)
    assert cs.findings(repo) == [], cs.findings(repo)
    # An ignored, untracked secrets/ is fine. A nested dir named secrets is not
    # the owner directory.
    (repo / "docs" / "secrets").mkdir(parents=True)
    (repo / "docs" / "secrets" / "a.md").write_text("doc\n")
    git(repo, "add", "docs/secrets/a.md")
    assert cs.findings(repo) == []

    # The staged blob is what gets committed. A key staged and then deleted or
    # replaced on disk still fires, and a clean file staged and then given a
    # key on disk does not.
    (repo / "gone.txt").write_text(HEADERS[0])
    git(repo, "add", "gone.txt")
    (repo / "gone.txt").unlink()
    assert cs.findings(repo) == ["gone.txt: holds a private key header"]
    (repo / "gone.txt").write_text("clean now\n")
    assert cs.findings(repo) == ["gone.txt: holds a private key header"]
    git(repo, "add", "gone.txt")
    assert cs.findings(repo) == []
    # A clean file staged and then given a key on disk fires too, because
    # git commit -a commits the working tree copy.
    (repo / "later.txt").write_text("clean\n")
    git(repo, "add", "later.txt")
    (repo / "later.txt").write_text(HEADERS[0])
    assert cs.findings(repo) == ["later.txt: holds a private key header in the working tree copy"]
    (repo / "later.txt").write_text("clean\n")
    assert cs.findings(repo) == []
    # An executable file is read too.
    (repo / "run.sh").write_text(HEADERS[2])
    (repo / "run.sh").chmod(0o755)
    git(repo, "add", "run.sh")
    assert cs.findings(repo) == ["run.sh: holds a private key header"]
    git(repo, "rm", "-q", "--cached", "run.sh")
    (repo / "run.sh").unlink()
    # A symlink entry is never followed, even to a key.
    outside = root / "outside.pem"
    outside.write_text(HEADERS[0])
    (repo / "link.pem").symlink_to(outside)
    git(repo, "add", "link.pem")
    assert cs.findings(repo) == []


def der(tag: int, content: bytes) -> bytes:
    """One DER element, short or long form length."""
    length = len(content)
    if length < 0x80:
        return bytes([tag, length]) + content
    raw = length.to_bytes((length.bit_length() + 7) // 8, "big")
    return bytes([tag, 0x80 | len(raw)]) + raw + content


def integer(value: int) -> bytes:
    return der(0x02, value.to_bytes(max(1, (value.bit_length() + 8) // 8), "big"))


def hand_built() -> dict[str, bytes]:
    """Shapes no pinned library writes. A three prime PKCS#1 RSA key
    (RFC 8017 A.1.2, version 1 then the modulus) must fire, explicit
    ECParameters (RFC 3279, version 1, fieldID, curve, base) must not."""
    numbers = [integer(n) for n in (0xC5A3 << 1000 | 7, 65537, 3 << 900, 5 << 300, 7 << 300, 11 << 300,
                                    13 << 300, 17 << 300)]
    other_prime = der(0x30, integer(19 << 300) + integer(23 << 300) + integer(29 << 300))
    prime_field = bytes.fromhex("06072a8648ce3d0101")
    return {
        "multi-prime-rsa": der(0x30, integer(1) + b"".join(numbers) + der(0x30, other_prime)),
        "quiet-ec-parameters": der(0x30, integer(1) + der(0x30, prime_field + integer((1 << 255) - 19))
                                   + der(0x30, der(0x04, b"\x01" * 32) + der(0x04, b"\x02" * 32))
                                   + der(0x04, b"\x04" + b"\x03" * 64) + integer((1 << 252) + 1) + integer(8)),
    }


def der_keys() -> dict[str, bytes]:
    """Real DER private keys from throwaway keys, one per container the check
    must catch, generated fresh so no key is ever committed."""
    from cryptography.hazmat.primitives import hashes, serialization
    from cryptography.hazmat.primitives.asymmetric import ec, ed25519, rsa
    from cryptography.hazmat.primitives.serialization import pkcs12
    from cryptography import x509
    from cryptography.x509.oid import NameOID
    import datetime as dt

    der, plain = serialization.Encoding.DER, serialization.NoEncryption()
    rsa_key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
    ec_key = ec.generate_private_key(ec.SECP256R1())
    name = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, "throwaway")])
    now = dt.datetime.now(dt.timezone.utc)
    cert = (x509.CertificateBuilder().subject_name(name).issuer_name(name).public_key(ec_key.public_key())
            .serial_number(1).not_valid_before(now).not_valid_after(now + dt.timedelta(days=1))
            .sign(ec_key, hashes.SHA256()))
    return {
        "pkcs1-rsa": rsa_key.private_bytes(der, serialization.PrivateFormat.TraditionalOpenSSL, plain),
        "pkcs8-rsa": rsa_key.private_bytes(der, serialization.PrivateFormat.PKCS8, plain),
        "sec1-ec": ec_key.private_bytes(der, serialization.PrivateFormat.TraditionalOpenSSL, plain),
        "pkcs8-ec": ec_key.private_bytes(der, serialization.PrivateFormat.PKCS8, plain),
        "pkcs8-ed25519": ed25519.Ed25519PrivateKey.generate().private_bytes(
            der, serialization.PrivateFormat.PKCS8, plain),
        "pkcs8-encrypted": ec_key.private_bytes(der, serialization.PrivateFormat.PKCS8,
                                                serialization.BestAvailableEncryption(b"throwaway")),
        "pkcs12": pkcs12.serialize_key_and_certificates(b"x", ec_key, cert, None,
                                                        serialization.BestAvailableEncryption(b"throwaway")),
        # Public material, never a finding.
        "quiet-cert": cert.public_bytes(der),
        "quiet-spki": ec_key.public_key().public_bytes(der, serialization.PublicFormat.SubjectPublicKeyInfo),
        "quiet-pkcs1-public": rsa_key.public_key().public_bytes(der, serialization.PublicFormat.PKCS1),
    }


def check_renamed_and_working_tree(root: Path) -> None:
    """#258. Renamed raw DER keys and PuTTY keys fire on content, and the
    working tree and untracked files are read, ignored files are not."""
    repo = fresh_repo(root, "renamed")
    for kind, data in (der_keys() | hand_built()).items():
        name = f"{kind}.bin"
        blob = add_blob(repo, data)
        git(repo, "update-index", "--add", "--cacheinfo", f"100644,{blob},{name}")
        expected = [] if kind.startswith("quiet-") else [f"{name}: is a DER private key"]
        assert cs.findings(repo) == expected, (kind, cs.findings(repo))
        if expected:
            # A trailing byte or a cut makes it not one DER element, which
            # keeps random binaries from matching. The key itself still fires.
            assert not cs.is_der_private_key(data + b"\n") and not cs.is_der_private_key(data[:-1]), kind
        git(repo, "rm", "-q", "--cached", name)
    for data in (b"", b"\x30", b"\x30\x00", b"\x30\x84\xff\xff\xff\xff", b"\x30\x03\x02\x01\x00",
                 b"\x30\x80\x02\x01\x00\x30\x00\x00\x00", b"\x00" * 64):
        assert not cs.is_der_private_key(data), data
    # PuTTY keys fire on their first line under any name, versions 2 and 3.
    for version in (2, 3):
        blob = add_blob(repo, f"PuTTY-User-Key-File-{version}: ssh-ed25519\nEncryption: none\n".encode())
        git(repo, "update-index", "--add", "--cacheinfo", f"100644,{blob},notes.txt")
        assert cs.findings(repo) == ["notes.txt: holds a private key header"], cs.findings(repo)
        git(repo, "rm", "-q", "--cached", "notes.txt")
    blob = add_blob(repo, b"see PuTTY-User-Key-File-3: in the docs\n")
    git(repo, "update-index", "--add", "--cacheinfo", f"100644,{blob},notes.txt")
    assert cs.findings(repo) == []
    git(repo, "rm", "-q", "--cached", "notes.txt")

    # Untracked files that git add -A would stage are read, by name and by
    # content. Ignored files are not.
    (repo / ".gitignore").write_text("ignored/\n*.local\n")
    git(repo, "add", ".gitignore")
    keys = der_keys()
    (repo / "renamed.dat").write_bytes(keys["pkcs8-rsa"])
    (repo / "id.ppk").write_text("anything\n")
    (repo / "copy.txt").write_text(HEADERS[0])
    assert sorted(cs.findings(repo)) == ["copy.txt: untracked and not ignored, holds a private key header",
                                         "id.ppk: untracked and not ignored, has a binary key store name",
                                         "renamed.dat: untracked and not ignored, is a DER private key"]
    code, out, err = run(["--root", str(repo)])
    assert code == 1 and "BEGIN" not in out + err, (out, err)
    for name in ("renamed.dat", "id.ppk", "copy.txt"):
        (repo / name).unlink()
    (repo / "ignored").mkdir()
    (repo / "ignored" / "key.p12").write_bytes(keys["pkcs12"])
    (repo / "owner.local").write_text(HEADERS[0])
    assert cs.findings(repo) == []
    # An untracked symlink is never followed, even to a key outside.
    outside = root / "outside-renamed.der"
    outside.write_bytes(keys["sec1-ec"])
    (repo / "link.der").symlink_to(outside)
    assert cs.findings(repo) == []
    (repo / "link.der").unlink()
    # A tracked file that becomes a DER key on disk fires through git commit -a.
    (repo / "data.bin").write_bytes(b"\x00\x01")
    git(repo, "add", "data.bin")
    (repo / "data.bin").write_bytes(keys["pkcs1-rsa"])
    assert cs.findings(repo) == ["data.bin: is a DER private key in the working tree copy"], cs.findings(repo)
    # A tracked file deleted on disk is listed as modified and skipped.
    (repo / "data.bin").unlink()
    assert cs.findings(repo) == []
    # A tracked file under a folder that became a link to a key outside is
    # never read through the link (#262).
    (repo / "d").mkdir()
    (repo / "d" / "a.txt").write_text("clean\n")
    git(repo, "add", "d/a.txt")
    elsewhere = root / "elsewhere"
    elsewhere.mkdir()
    (elsewhere / "a.txt").write_text(HEADERS[0])
    shutil.rmtree(repo / "d")
    (repo / "d").symlink_to(elsewhere, target_is_directory=True)
    assert cs.read_on_disk(repo, "d/a.txt") is None
    assert cs.findings(repo) == [], cs.findings(repo)
    (repo / "d").unlink()
    # A tracked file turned into a FIFO is skipped without blocking, in a
    # child process so a hang fails the test instead of stalling it.
    (repo / "pipe.txt").write_text("clean\n")
    git(repo, "add", "pipe.txt")
    (repo / "pipe.txt").unlink()
    os.mkfifo(repo / "pipe.txt")
    result = subprocess.run([sys.executable, str(Path(cs.__file__)), "--root", str(repo)], capture_output=True,
                            text=True, timeout=30, check=False)
    assert result.returncode == 0, (result.stdout, result.stderr)
    (repo / "pipe.txt").unlink()


def check_gitignore(root: Path) -> None:
    """The real .gitignore ignores secrets as a directory, a symlink or a file.
    A trailing slash rule would match only the directory (#45)."""
    shutil.copy(Path(cs.ROOT) / ".gitignore", root / "gitignore-copy")
    for kind in ("dir", "link", "file"):
        repo = fresh_repo(root, f"ignore-{kind}")
        shutil.copy(root / "gitignore-copy", repo / ".gitignore")
        target = root / f"owner-secrets-{kind}"
        target.mkdir()
        if kind == "dir":
            (repo / "secrets").mkdir()
            (repo / "secrets" / ".env").write_text("placeholder\n")
        elif kind == "link":
            (repo / "secrets").symlink_to(target, target_is_directory=True)
        else:
            (repo / "secrets").write_text("placeholder\n")
        # A control file, so a rule that ignores everything cannot pass.
        (repo / "control.txt").write_text("placeholder\n")
        result = subprocess.run(["git", "-C", str(repo), "status", "--porcelain", "--untracked-files=all"],
                                check=True, capture_output=True, text=True)
        assert "secrets" not in result.stdout, (kind, result.stdout)
        assert "control.txt" in result.stdout, (kind, result.stdout)


def check_errors(root: Path) -> None:
    plain = root / "not-a-repo"
    plain.mkdir()
    code, _, err = run(["--root", str(plain)])
    assert code == 2 and "cannot list tracked files" in err, err
    assert run(["--bogus"])[0] == 2
    # The committed tree is clean.
    assert run([])[0] == 0


def check_lint_exit_codes(root: Path) -> None:
    """lint.sh passes only on exit 0 from the check. A fake python returns a
    chosen code for the check and runs the real one for everything else, and a
    fake cppcheck passes, so only the secrets check decides."""
    bin_dir = root / "bin"
    bin_dir.mkdir()
    fake_python = bin_dir / "python"
    fake_python.write_text("#!/usr/bin/env bash\n"
                           'if [[ "$1" == tools/check_secrets.py ]]; then exit "${FAKE_SECRETS_RC}"; fi\n'
                           f'exec "{sys.executable}" "$@"\n')
    fake_cppcheck = bin_dir / "cppcheck"
    fake_cppcheck.write_text("#!/usr/bin/env bash\nexit 0\n")
    for path in (fake_python, fake_cppcheck):
        path.chmod(path.stat().st_mode | stat.S_IXUSR)
    lint = Path(cs.ROOT) / "tools" / "lint.sh"
    for rc, expected in ((0, 0), (1, 1), (2, 1), (127, 1)):
        env = dict(os.environ, PATH=f"{bin_dir}{os.pathsep}{os.environ['PATH']}", FAKE_SECRETS_RC=str(rc))
        result = subprocess.run(["bash", str(lint)], env=env, capture_output=True, text=True, check=False)
        assert result.returncode == expected, (rc, result.returncode, result.stderr)
        if rc not in (0, 1):
            assert f"tracked secrets check failed to run (exit {rc})" in result.stderr, result.stderr


def main() -> None:
    with tempfile.TemporaryDirectory() as raw:
        root = Path(raw)
        check_findings(root)
        check_renamed_and_working_tree(root)
        check_gitignore(root)
        check_errors(root)
        check_lint_exit_codes(root)
    print("check_secrets tests passed")


if __name__ == "__main__":
    main()
