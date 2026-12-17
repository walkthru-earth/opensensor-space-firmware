"""Host tests for the read-only esptool and espefuse wrappers (#258).

tools/esptool-read.sh backs the pixi chip, flash-id and mac tasks and
tools/espefuse-summary.sh backs efuse. Each must run only its read command
with connection options and refuse anything else before esptool starts. A
fake python on PATH records the argv it would have run, so nothing touches a
serial port. The reset and chip choices the wrappers allow must equal the
click choices of the pinned esptool and espefuse.
"""

from __future__ import annotations

import json
import os
from pathlib import Path
import shlex
import stat
import subprocess
import sys
import tempfile
import tomllib

import espefuse
import esptool

ROOT = Path(__file__).resolve().parents[1]
ESPTOOL = ROOT / "tools" / "esptool-read.sh"
ESPEFUSE = ROOT / "tools" / "espefuse-summary.sh"
OPTIONS = ROOT / "tools" / "esp-read-options.sh"
PORT = "/dev/cu.fake-port"


def fake_python(directory: Path) -> None:
    """A python on PATH that appends its argv as one JSON line and exits 0."""
    script = directory / "python"
    script.write_text(f"#!{sys.executable}\n"
                      "import json, pathlib, sys\n"
                      f"with pathlib.Path({str(directory / 'argv.jsonl')!r}).open('a') as log:\n"
                      "    log.write(json.dumps(sys.argv[1:]) + '\\n')\n")
    script.chmod(script.stat().st_mode | stat.S_IXUSR)


def run(directory: Path, argv: list[str]) -> tuple[int, str, list[list[str]]]:
    log = directory / "argv.jsonl"
    log.unlink(missing_ok=True)
    env = dict(os.environ, PATH=f"{directory}{os.pathsep}{os.environ['PATH']}")
    result = subprocess.run(["bash", *argv], env=env, capture_output=True, text=True, check=False, cwd=ROOT)
    calls = [json.loads(line) for line in log.read_text().splitlines()] if log.exists() else []
    return result.returncode, result.stderr, calls


def check_pixi_tasks(directory: Path) -> None:
    """Every pixi task that calls a wrapper still runs, with a port."""
    tasks = tomllib.loads((ROOT / "pixi.toml").read_text())["tasks"]
    wrapped = {name: shlex.split(command) for name, command in tasks.items()
               if isinstance(command, str) and command.split()[0] in ("tools/esptool-read.sh",
                                                                       "tools/espefuse-summary.sh")}
    assert set(wrapped) == {"chip", "flash-id", "mac", "efuse"}, sorted(wrapped)
    expected = {"chip": "chip-id", "flash-id": "flash-id", "mac": "read-mac"}
    for name, words in wrapped.items():
        for extra in ([], ["--port", PORT], [f"--port={PORT}"], ["-p", PORT, "--baud", "115200"],
                      ["--port", "/dev/ttyACM0", "--before", "default-reset"], ["-p", "rfc2217://host:4000"],
                      ["--port", "socket://10.0.0.5:3333"], ["--port", "COM7"]):
            code, err, calls = run(directory, [*words, *extra])
            assert code == 0, (name, extra, err)
            if name == "efuse":
                assert calls == [["-m", "espefuse", *extra, "summary"]], (name, calls)
            else:
                assert calls == [["-m", "esptool", "--chip", "esp32s3", *extra, expected[name]]], (name, calls)
    print("PASS esp read wrappers: chip, flash-id, mac and efuse pixi tasks run their read command")


def shell_choices(name: str) -> list[str]:
    """The words of one choice array in esp-read-options.sh."""
    script = f'source "$1" && printf "%s\\n" "${{{name}[@]}}"'
    result = subprocess.run(["bash", "-c", script, "bash", str(OPTIONS)], capture_output=True, text=True,
                            check=True)
    return result.stdout.splitlines()


def click_choices(command: object, name: str) -> list[str]:
    params = [param for param in command.params if param.name == name]
    assert len(params) == 1, (command, name)
    return list(params[0].type.choices)


def check_choices(directory: Path) -> None:
    """The wrapper choice lists match the pinned tools, and each choice runs."""
    lists = {name: shell_choices(name) for name in ("ESP_READ_BEFORE", "ESP_READ_AFTER", "ESP_READ_CHIP")}
    assert lists["ESP_READ_BEFORE"] == click_choices(esptool.cli, "before"), lists["ESP_READ_BEFORE"]
    assert lists["ESP_READ_BEFORE"] == click_choices(espefuse.cli, "before"), lists["ESP_READ_BEFORE"]
    assert lists["ESP_READ_AFTER"] == click_choices(esptool.cli, "after"), lists["ESP_READ_AFTER"]
    assert lists["ESP_READ_CHIP"] == click_choices(espefuse.cli, "chip"), lists["ESP_READ_CHIP"]
    allowed = [[str(ESPTOOL), "chip-id", "--before", value] for value in lists["ESP_READ_BEFORE"]]
    allowed += [[str(ESPTOOL), "chip-id", "--before=" + value] for value in lists["ESP_READ_BEFORE"]]
    allowed += [[str(ESPEFUSE), "--before", value] for value in lists["ESP_READ_BEFORE"]]
    allowed += [[str(ESPTOOL), "chip-id", option, value] for value in lists["ESP_READ_AFTER"]
                for option in ("--after", "-a")]
    allowed += [[str(ESPEFUSE), option, value] for value in lists["ESP_READ_CHIP"] for option in ("--chip", "-c")]
    allowed += [[str(ESPEFUSE), "--chip=" + value] for value in lists["ESP_READ_CHIP"]]
    for argv in allowed:
        code, err, calls = run(directory, argv)
        assert code == 0 and len(calls) == 1, (argv, err)
    print(f"PASS esp read wrappers: before, after and chip choices equal esptool {esptool.__version__} and "
          f"espefuse, {len(allowed)} choice invocations run")


def check_refusals(directory: Path) -> None:
    refused = [
        # Only the three read commands.
        [str(ESPTOOL)],
        [str(ESPTOOL), "write-flash", "0", "app.bin"],
        [str(ESPTOOL), "erase-flash"],
        [str(ESPTOOL), "erase-region", "0", "4096"],
        [str(ESPTOOL), "read-flash", "0", "16", "out.bin"],
        [str(ESPTOOL), "--port", PORT],
        # A write command slipped in after the read command, or as a bare word.
        [str(ESPTOOL), "chip-id", "--port", PORT, "write-flash", "0", "app.bin"],
        [str(ESPTOOL), "flash-id", "erase-flash"],
        # The chip is fixed, unknown and voltage options are refused, and a
        # value option needs its value.
        [str(ESPTOOL), "chip-id", "--chip", "esp32"],
        [str(ESPTOOL), "chip-id", "--override-vddsdio", "1.8V"],
        [str(ESPTOOL), "chip-id", "--port"],
        [str(ESPTOOL), "chip-id", "-p=" + PORT],
        [str(ESPTOOL), "chip-id", "--no-stub=1"],
        # espefuse runs every command on its line, so no second command,
        # no confirmation bypass and no virtual or table options.
        [str(ESPEFUSE), "--port", PORT, "burn-efuse", "WR_DIS", "1"],
        [str(ESPEFUSE), "--port", PORT, "--do-not-confirm"],
        [str(ESPEFUSE), "burn-key", "BLOCK_KEY0", "key.bin", "XTS_AES_128_KEY"],
        [str(ESPEFUSE), "--virt"],
        [str(ESPEFUSE), "--extend-efuse-table", "t.csv"],
        [str(ESPEFUSE), "--port"],
        # Both tools expand an @ word into the words of that file before they
        # parse, so an @ word is refused anywhere, as a value or alone (#262).
        [str(ESPEFUSE), "--port", "@burn.txt"],
        [str(ESPEFUSE), "-p", "@burn.txt"],
        [str(ESPEFUSE), "--port=@burn.txt"],
        [str(ESPEFUSE), "-b", "@burn.txt"],
        [str(ESPEFUSE), "@burn.txt"],
        [str(ESPTOOL), "chip-id", "--port", "@write.txt"],
        [str(ESPTOOL), "chip-id", "--baud", "@write.txt"],
        [str(ESPTOOL), "read-mac", "@write.txt"],
        # One argv word with white space never matches an option, so it
        # cannot make the guard skip the next word (#262).
        [str(ESPEFUSE), "-p --baud", "burn-efuse"],
        [str(ESPTOOL), "chip-id", "-p --baud", "erase-flash"],
        [str(ESPTOOL), "chip-id", "--no-stub --port", "x"],
        [str(ESPTOOL), "chip-id", "--port", PORT + " write-flash"],
        [str(ESPTOOL), "chip-id", "--port", PORT + "\nwrite-flash"],
        [str(ESPTOOL), "chip-id", "--trace\t"],
        # A value must have the shape of its option.
        [str(ESPTOOL), "chip-id", "--port", "write-flash"],
        [str(ESPTOOL), "chip-id", "--port", "/tmp/args"],
        [str(ESPTOOL), "chip-id", "--baud", "fast"],
        [str(ESPTOOL), "chip-id", "--before", "--port"],
        [str(ESPTOOL), "chip-id", "--connect-attempts", "1x"],
        [str(ESPEFUSE), "--chip", "esp32s3 burn-efuse"],
        [str(ESPEFUSE), "--port", ""],
        # A reset or chip value must be one exact choice of the pinned tool,
        # never a command name, a case variant, a prefix or a suffix.
        [str(ESPTOOL), "chip-id", "--before", "burn-efuse"],
        [str(ESPTOOL), "chip-id", "--before=burn-efuse"],
        [str(ESPEFUSE), "--before", "burn-efuse"],
        [str(ESPEFUSE), "--before=burn-efuse"],
        [str(ESPTOOL), "chip-id", "--after", "write-flash"],
        [str(ESPTOOL), "chip-id", "-a", "erase-flash"],
        [str(ESPTOOL), "chip-id", "--before", "Default-Reset"],
        [str(ESPTOOL), "chip-id", "--before", "no"],
        [str(ESPTOOL), "chip-id", "--before", "default-reset-x"],
        [str(ESPTOOL), "chip-id", "--after", "hard-reset2"],
        [str(ESPEFUSE), "--chip", "burn-efuse"],
        [str(ESPEFUSE), "-c", "esp32x"],
        [str(ESPEFUSE), "--chip=esp32s"],
        [str(ESPEFUSE), "--chip", "ESP32S3"],
        [str(ESPEFUSE), "--chip", "esp8266"],
        # espefuse takes --after, but its wrapper does not forward it.
        [str(ESPEFUSE), "--after", "no-reset"],
        # A prefix or a joined name of an allowed option is not that option.
        [str(ESPTOOL), "chip-id", "--por", PORT],
        [str(ESPTOOL), "chip-id", "--port-", PORT],
        [str(ESPTOOL), "chip-id", "port", PORT],
    ]
    for argv in refused:
        code, err, calls = run(directory, argv)
        assert code == 2, (argv, code, err)
        assert calls == [], (argv, calls)
        assert err.strip(), argv
    # The flags each wrapper takes still pass on their own.
    for argv in ([str(ESPTOOL), "flash-id", "--port", PORT, "--no-stub", "--trace", "-v", "--connect-attempts", "3",
                  "--after", "no-reset", "--port-filter", "vid=12346"],
                 [str(ESPEFUSE), "--chip", "esp32s3", "-p", PORT, "-d"]):
        code, err, calls = run(directory, argv)
        assert code == 0 and len(calls) == 1, (argv, err)
    print(f"PASS esp read wrappers: {len(refused)} write, @ file, white space, unknown or malformed invocations "
          "refused before esptool")


def main() -> None:
    with tempfile.TemporaryDirectory() as raw:
        directory = Path(raw)
        fake_python(directory)
        check_pixi_tasks(directory)
        check_choices(directory)
        check_refusals(directory)
    print("esp read wrapper tests passed")


if __name__ == "__main__":
    main()
