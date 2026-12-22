"""Check what the two e-paper drivers put on the SPI bus, on the host.

The real drivers run against a fake bus, GPIO, clock and heap. Each scenario
gives a trace of every pin change, delay and transfer with its bytes. The
hashes below are the traces of the drivers as they were at 3a45bf5, before the
frames left internal memory and before both drivers shared
epaper_ui/frame_stream.h. A driver that sends one other byte, cuts a transfer
elsewhere or waits another time fails here.

To check a hash against an older driver, give a folder with its .cpp and .h.

  python tools/test_epd_bus.py --baseline crowpanel=<folder>

A hash moves only with a deliberate change to what a driver sends. No device
is accessed, and the fake bus says nothing about the glass.
"""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import os
from pathlib import Path
import re
import subprocess
import tempfile

from host_cxx import CXX_STD

ROOT = Path(__file__).resolve().parent.parent
UI = ROOT / "firmware/common/epaper_ui"
TEXT = ROOT / "firmware/common/text/src"
FAKES = ROOT / "tools/epd_host_fakes"
STREAM = UI / "include/epaper_ui/frame_stream.h"
PANELS = {
    "crowpanel": (ROOT / "firmware/esp-idf-crowpanel-epaper/display", "epd_uc8276c", []),
    "epaper397": (ROOT / "firmware/esp-idf-waveshare-epaper-397/display", "epd_ssd1677",
                  ["-DEPD_SSD1677"]),
}
# sha256 of each trace. The fault scenarios of one kind share one hash.
GOLDEN: dict[str, dict[str, str]] = {
    "crowpanel": {
        "begin-bus-fails": "d73cfb022f3e120037bc46ecb19ca870ea14fa42de876f6a02902d4d4763523a",
        "begin-device-fails": "cc3bac92dee256d2078b431c42baa9e3927db51fde13257085f9e42984631cb9",
        "fault-full-busy": "654c949d1f6ef25e1044908a4556fe709ae892f4c32cba8fed576364d0340bef",
        "fault-full-spi": "15eb3de55fc029041062d4e9ac753320ac449508bc79e17620675ca3889f973f",
        "fault-partial-busy": "bb49fd831888c4ae187412696b06394604ee64bf9e3fdc990ecd61fdb20a4c13",
        "fault-partial-spi": "ed547af95d6dbd3735eaeb81d86ae2c70938eeb778fcab8cd4adbdd40462642c",
        "full": "7152d90d8fba17503031228d251847ef9ed90e1985ab07f24b7dcc626b649aa5",
        "partial-0": "426d53c40feccae48831b9447f294b72acbe63845e12f94e35ce1f663afc1565",
        "partial-first-is-full": "aa3a871b682727447d5c47319a0a0e7c55b879796ad1a89a0dd658346d68857b",
        "refused": "69ceaa02d4379686f83eb9aee0a5a5f081e664e83897654827678e3f75d52cc9",
        "rotation": "e3295c2fec202fd513c3f74905cf4d08b6e3734040769554fdb9d3814fc73bb3",
        "sleep": "caa21eda823e3238e8bf561cb54ee0aac183be59c9556546c86209a99da21734",
        "stuck-at-begin": "a6f6520acdb603822507ea7caacbcf0de11a0602b77a656149fa9bd56c262c32",
        "stuck-at-reset": "1e4d113deb7723eb2637f2734e8fad20a47e75de5ab35c5200bd382428a53515",
    },
    "epaper397": {
        "begin-bus-fails": "1448073c1945585a6d0c6d1aeb185f5bfaafe9565c4b7cdb19c5f958e0d40228",
        "begin-device-fails": "52431d46291960d4347ab6f2169248bbe7b8ad743e4e5d72b454530a00ace6c2",
        "fault-full-busy": "061ff4724d5aa0f0cc9fdcdb080287198ec423ec3e1c4d474f8d58798303d147",
        "fault-full-spi": "1afea7412d98096ff2bc14229935de43d77eafa1e7310b9676041ad085ba8d33",
        "fault-partial-busy": "cd9a81152af5d4d3d7b75cdd42d4f8e963e25c83e9bf58524ec26115b5277e75",
        "fault-partial-spi": "d6d331024a17427c232fd5fd713863f50c9e58e103666316e596a64060540bdf",
        "full": "0ce7975e95c75ba9899821c96d14787c65fa18629a39f4b1e7fe35c0680c90c5",
        "partial-0": "b2baa378d36f4b2cf8eed99b430325d176644e3e671336402eb2b48131fdfa2d",
        "partial-1": "d330532a9bd426aa4b5ee78ed7485d13c7adca1219a5578c432c49eb793a299b",
        "partial-2": "1663a43364fdadbf457354b46a55d295da9799cdc48bdaf1ef29fabe3114369d",
        "partial-3": "1a1e4cc2d9e4c3d027caf5bb5a14e6542def4803d1e9655ef03e4ccb83ec0451",
        "partial-4": "c223d2bd1e1c715d1020aea974525d2fb32ca22e07c1739acf6c96e448785ad2",
        "partial-5": "0c47ae7b37b3347d7c32545046299a0efb3d4e95638d94ea7c6eb52a50481216",
        "partial-6": "b51c8fe66ef7bb2de248d8b3dcb2b759d9f047f9ac0b58e74f3ac6445d9c233d",
        "partial-7": "3e6e604687494882114d55fe63c39a1d4f4beb9626b0199ec674192dfaf3106d",
        "partial-8": "7f7809097bbee08af9c524bad4d4f943b47b782ac490978cc64281599fac5291",
        "partial-first-is-full": "326f451f435739cce9e7fdd646c75f69443dbe23d95cdf55339964fb9909f62a",
        "refused": "989ecbb14bbd1aee7d2dec8dfebce56eb65bced86b04847cc492d161005bff77",
        "rotation": "60886f5aedff6320d5a2994da35de791ce028c21ad61eb8b1d6584812833c96c",
        "sleep": "930e7bfbbc75e14cacd590d66d3f4d42be0928b5ac55dba328767083eda06c68",
        "stuck-at-begin": "6f1c6879aba95861f1c993a5f95b7a28da95ad55eb81eeb073aa0017bebd08bb",
        "stuck-at-reset": "3c078b5501a22f4695c72a1b19d99f0aa5190c16ecc8751165c9fa6590d68c78",
    },
}

# (name, panel or "stream", text that occurs once, replacement)
MUTANTS: tuple[tuple[str, str, str, str], ...] = (
    ("keep a byte of the last block", "stream", "  return send(std::span<const std::uint8_t>{block.first(fill)});",
     "  return send(std::span<const std::uint8_t>{block.first(fill - 1)});"),
    ("send a whole block at the end", "stream", "  return send(std::span<const std::uint8_t>{block.first(fill)});",
     "  return send(std::span<const std::uint8_t>{block});"),
    ("drop the rest of a frame", "stream", "  return send(std::span<const std::uint8_t>{block.first(fill)});",
     "  return {};"),
    ("send an empty transfer after a full block", "stream", "  if (fill == 0)\n    return {};\n", ""),
    ("cut the block one byte early", "stream", "if (fill == block.size()) {",
     "if (fill + 1 >= block.size()) {"),
    ("never start the block over", "stream", "        fill = 0;\n", "        fill = block.size() - 1;\n"),
    ("ignore a failed transfer", "stream", "; !r)\n          return r;", "; !r)\n          fill = 0;"),
    ("start at the frame row and not the window row", "stream",
     "static_cast<std::size_t>(window.y) * stride", "static_cast<std::size_t>(window.h) * stride"),
    ("start every row at x 0", "stream", "static_cast<std::size_t>(window.x / 8)",
     "static_cast<std::size_t>(window.x / 8) * 0"),
    ("send whole rows of a narrow window", "stream", "frame.subspan(first + y * stride, row_bytes)",
     "frame.subspan(first + y * row_bytes, row_bytes)"),
    ("lose the last row", "stream", "for (std::size_t y = 0; y < rows; ++y)",
     "for (std::size_t y = 0; y + 1 < rows || y == 0; ++y)"),
    ("send with no block", "stream", "  if (block.empty())\n    return std::unexpected(Error::NoMemory);\n",
     "  if (block.empty())\n    return {};\n"),
    ("base plane from the new frame", "crowpanel", "send_frame(mode == Mode::Partial ? shown : frame)",
     "send_frame(mode == Mode::Partial ? frame : shown)"),
    ("partial with the new frame as its base", "crowpanel",
     "  std::memcpy(prev_, frame.data(), kBytes);\n", ""),
    ("keep the frame after the refresh", "crowpanel", "  have_prev_ = result.has_value();\n",
     "  have_prev_ = true;\n"),
    ("frame bytes with DC low", "crowpanel",
     "  gpio_set_level(pin(pins_.dc), 1);\n  return stream_window(",
     "  gpio_set_level(pin(pins_.dc), 0);\n  return stream_window("),
    ("invert the frame", "crowpanel", "        std::ranges::copy(from, to.begin());\n",
     "        std::ranges::transform(from, to.begin(), [](std::uint8_t b) {\n"
     "          return static_cast<std::uint8_t>(~b);\n        });\n"),
    ("another block size", "crowpanel", "kChunk = 4092;", "kChunk = 4096;"),
    ("ignore a failed frame transfer", "crowpanel", "  if (auto r = send_frame(frame); !r)\n    return r;\n",
     "  static_cast<void>(send_frame(frame));\n"),
    ("swap the waveforms", "crowpanel", "luts(mode == Mode::Partial ? kLutPart : kLutFull)",
     "luts(mode == Mode::Partial ? kLutFull : kLutPart)"),
    ("skip the BUSY wait", "crowpanel", "const auto idle = wait_idle(10000);",
     "const std::expected<void, Error> idle{};"),
    ("frame in internal memory", "crowpanel", "heap_caps_malloc(kBytes, MALLOC_CAP_SPIRAM)",
     "heap_caps_malloc(kBytes, MALLOC_CAP_INTERNAL)"),
    ("transfer block in PSRAM", "crowpanel", "heap_caps_malloc(kChunk, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL)",
     "heap_caps_malloc(kChunk, MALLOC_CAP_SPIRAM)"),
    ("leak the frame", "crowpanel", "    heap_caps_free(prev_);\n", ""),
    ("leak the block", "crowpanel", "    heap_caps_free(block_);\n", ""),
    ("ignore a failed frame allocation", "crowpanel", "if (block_ == nullptr || prev_ == nullptr)",
     "if (block_ == nullptr)"),
    ("ignore a failed block allocation", "crowpanel", "if (block_ == nullptr || prev_ == nullptr)",
     "if (prev_ == nullptr)"),
    ("keep the bus after a failure", "crowpanel", "    static_cast<void>(spi_bus_free(SPI2_HOST));\n", ""),
    ("send the ePaper-3.97 frame as it is", "epaper397", "static_cast<std::uint8_t>(~byte)",
     "static_cast<std::uint8_t>(byte)"),
    ("send the whole ePaper-3.97 frame for a window", "epaper397", "frame, kStride, window, {chunk_, kChunk}",
     "frame, kStride, (static_cast<void>(window), kAll), {chunk_, kChunk}"),
    ("keep the old UC8276C BUSY time", "crowpanel", "  busy_ms_ = 0;\n", ""),
    ("keep the old SSD1677 BUSY time", "epaper397", "  busy_ms_ = 0;\n", ""),
    ("call a UC8276C full one partial", "crowpanel", "    drawn_ = Refresh::Full;\n", ""),
    ("call an SSD1677 full one partial", "epaper397", "drawn_ = mode = Refresh::Full;", "mode = Refresh::Full;"),
    ("call an SSD1677 fast one full", "epaper397", "    result = show_whole(frame, State::Fast);\n",
     "    drawn_ = Refresh::Full;\n    result = show_whole(frame, State::Fast);\n"),
    ("lose the UC8276C BUSY time", "crowpanel", "(esp_timer_get_time() - started) / 1000", "0 * started"),
    ("lose the SSD1677 BUSY time", "epaper397", "(esp_timer_get_time() - started) / 1000", "0 * started"),
)

FLAGS = [CXX_STD, "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers"]
SANITIZE = ["-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]


def compile_objects(directory: Path, flags: list[str]) -> list[str]:
    """The shared UI sources the rotation scenario draws through."""
    sources = sorted((UI / "src").glob("*.cpp")) + sorted(TEXT.glob("*.cpp"))

    def one(source: Path) -> str:
        out = directory / f"{source.stem}.o"
        subprocess.run(["clang++", *flags, f"-I{UI / 'include'}", f"-I{TEXT}",
                        f"-I{ROOT / 'firmware/common/src'}", "-c", str(source), "-o", str(out)], check=True)
        return str(out)

    with ThreadPoolExecutor(max_workers=os.cpu_count()) as pool:
        return list(pool.map(one, sources))


def include_flags(panel: str, source: Path, override: Path | None = None) -> list[str]:
    """`source` holds the driver. `override` is an include folder that wins."""
    display, _, defines = PANELS[panel]
    includes = ([override] if override else []) + [
        source, FAKES, UI / "include", display.parent, display, ROOT / "firmware/common/src", TEXT]
    return [*defines, *[f"-I{path}" for path in includes]]


def compile_harness(directory: Path, panel: str, flags: list[str], source: Path | None = None) -> str:
    """The scenarios for one panel, compiled once and linked with each driver."""
    out = directory / f"{panel}-harness.o"
    subprocess.run(["clang++", *flags, *include_flags(panel, source or PANELS[panel][0]), "-c",
                    str(ROOT / "tools/test_epd_bus.cpp"), "-o", str(out)], check=True)
    return str(out)


def build_driver(out: Path, panel: str, source: Path, objects: list[str], flags: list[str],
                 override: Path | None = None) -> None:
    subprocess.run(["clang++", *flags, *include_flags(panel, source, override),
                    str(source / f"{PANELS[panel][1]}.cpp"), *objects, "-o", str(out)],
                   check=True, capture_output=override is not None, text=True)


def traces(executable: Path, *arguments: str) -> dict[str, str]:
    """Hash of each scenario, or raises when a check inside the test fails."""
    text = subprocess.run([str(executable), *arguments], check=True, capture_output=True,
                          text=True, timeout=300).stdout
    groups: dict[str, list[str]] = {}
    for part in text.split("S ")[1:]:
        name, body = part.split("\n", 1)
        groups.setdefault(re.sub(r"^(fault-.*)-\d+$", r"\1", name), []).append(body)
    return {name: hashlib.sha256("S".join(bodies).encode()).hexdigest() for name, bodies in groups.items()}


def differences(got: dict[str, str], want: dict[str, str]) -> list[str]:
    return [f'"{name}": "{got.get(name)}"' for name in sorted(got.keys() | want.keys())
            if got.get(name) != want.get(name)]


def survives(directory: Path, index: int, objects: dict[str, list[str]], flags: list[str]) -> bool:
    """True when the tests still pass with this mutant."""
    name, target, old, new = MUTANTS[index]
    work = directory / f"mutant-{index}"
    header = work / "include/epaper_ui"
    header.mkdir(parents=True)
    stream = STREAM.read_text()
    panels = list(PANELS) if target == "stream" else [target]
    if target == "stream":
        assert stream.count(old) == 1, f"mutant text is not unique, {name}"
        (header / STREAM.name).write_text(stream.replace(old, new))
    try:
        if target == "stream":
            unit = work / "stream"
            subprocess.run(["clang++", *flags, f"-I{work / 'include'}", f"-I{UI / 'include'}",
                            str(ROOT / "tools/test_frame_stream.cpp"), "-o", str(unit)],
                           check=True, capture_output=True)
            subprocess.run([str(unit)], check=True, capture_output=True, timeout=60)
        for panel in panels:
            source, stem, _ = PANELS[panel]
            if target != "stream":
                text = (source / f"{stem}.cpp").read_text()
                assert text.count(old) == 1, f"mutant text is not unique, {name}"
                changed = work / "driver"
                changed.mkdir()
                (changed / f"{stem}.cpp").write_text(text.replace(old, new))
                (changed / f"{stem}.h").write_text((source / f"{stem}.h").read_text())
                source = changed
            executable = work / panel
            build_driver(executable, panel, source, objects[panel], flags, work / "include")
            if differences(traces(executable), GOLDEN[panel]):
                return False
    except subprocess.TimeoutExpired:
        return False
    except subprocess.CalledProcessError as error:
        # A mutant that does not compile proves nothing.
        assert error.cmd[0] != "clang++", f"mutant does not compile, {name}\n{error.stderr}"
        return False
    return True


def display_stops_logging(text: str) -> bool:
    """True when init_board can leave, or ask about the display, before logging starts."""
    start = text.index("  const bool display_ok = start_display();\n")
    between = text[start:text.index("  logging = oslogger::begin(", start)].split("\n", 1)[1]
    return "display_ok" in between or re.search(r"\breturn\b", between) is not None


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument("--baseline", action="append", default=[], metavar="PANEL=FOLDER",
                        help="compare the traces of an older driver and stop")
    args = parser.parse_args()
    board = (PANELS["crowpanel"][0].parent / "logger/main.cpp").read_text()
    call = "  const bool display_ok = start_display();\n"
    if display_stops_logging(board):
        raise SystemExit("the CrowPanel does not start logging without its display")
    assert display_stops_logging(board.replace(call, call + "  if (!display_ok)\n    return false;\n"))
    flags = FLAGS + (SANITIZE if args.sanitize else [])
    with tempfile.TemporaryDirectory(prefix="os-epd-bus-") as temporary:
        directory = Path(temporary)
        shared = compile_objects(directory, flags)
        for item in args.baseline:
            panel, folder = item.split("=", 1)
            executable = directory / f"{panel}-baseline"
            older = Path(folder).resolve()
            harness = compile_harness(directory, panel, flags, older)
            build_driver(executable, panel, older, [harness, *shared], flags)
            wrong = differences(traces(executable, "--trace-only"), GOLDEN.get(panel, {}))
            if wrong:
                raise SystemExit(f"{panel} baseline differs\n" + ",\n".join(wrong))
            print(f"{panel} baseline gives the same {len(GOLDEN[panel])} traces")
        if args.baseline:
            return
        unit = directory / "stream"
        subprocess.run(["clang++", *flags, f"-I{UI / 'include'}",
                        str(ROOT / "tools/test_frame_stream.cpp"), "-o", str(unit)], check=True)
        subprocess.run([str(unit)], check=True)
        with ThreadPoolExecutor(max_workers=len(PANELS)) as pool:
            harnesses = pool.map(lambda panel: compile_harness(directory, panel, flags), PANELS)
            objects = {panel: [harness, *shared] for panel, harness in zip(PANELS, harnesses, strict=True)}
        for panel, (display, _, _) in PANELS.items():
            executable = directory / panel
            build_driver(executable, panel, display, objects[panel], flags)
            wrong = differences(traces(executable), GOLDEN[panel])
            if wrong:
                raise SystemExit(f"{panel} puts other bytes on the bus\n" + ",\n".join(wrong))
        with ThreadPoolExecutor(max_workers=min(4, os.cpu_count() or 1)) as pool:
            alive = list(pool.map(lambda i: survives(directory, i, objects, flags), range(len(MUTANTS))))
        left = [MUTANTS[i][0] for i, lives in enumerate(alive) if lives]
        if left:
            raise SystemExit("mutants survived\n" + "\n".join(left))
    print(f"e-paper bus: {sum(len(g) for g in GOLDEN.values())} traces of both drivers equal the ones "
          f"before the frame streamer, frame streamer edges, driver memory, "
          f"{len(MUTANTS)} mutants caught (no panel was driven)")


if __name__ == "__main__":
    main()
