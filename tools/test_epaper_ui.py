"""Build and run the shared e-paper UI host tests and render the previews.

The component under firmware/common/epaper_ui/ is plain C++23 with no
ESP-IDF, so the host compiles the same pages every e-paper board shows.
Every run also renders every page for synthetic scenarios at each size
class and rotation, and checks the 400x300 r0 frames, the CrowPanel's
frames, against the sha256 goldens below, and a few Arabic 400x300 r0
frames against their own. With --preview it writes PNGs of every frame to
the ignored root artifacts/epaper-ui-preview/<size>/r<deg>/, the Arabic ones
under ar/<size>/r<deg>/.
PNG encoding uses only the standard library. No device is accessed.

A golden moves only with a deliberate change to what the CrowPanel shows.
Look at the new PNG first, then paste the hash the failure prints.
"""

from __future__ import annotations

import argparse
import hashlib
from pathlib import Path
import struct
import subprocess
import tempfile
import zlib

from host_cxx import CXX_STD

ROOT = Path(__file__).resolve().parent.parent
COMPONENT = ROOT / "firmware/common/epaper_ui"
# Two header only files come from the CrowPanel, restore_order.h from its
# logger/ and display_profile.h from its display/, which the test holds
# equal to the host 400 x 300 profile.
LOGGER = ROOT / "firmware/esp-idf-crowpanel-epaper/logger"
BOARD_DISPLAY = ROOT / "firmware/esp-idf-crowpanel-epaper/display"
# The ePaper-3.97 profile comes as display/display_profile.h from its board
# root, which also holds the board_io.h it reads the IMU mount from. The test
# holds it to the host 800 x 480 profile.
BOARD_397 = ROOT / "firmware/esp-idf-waveshare-epaper-397"
PREVIEW = ROOT / "artifacts/epaper-ui-preview"
# The shared text component, the string table, bidi and the Arabic fonts the
# Latin fonts fall back to.
TEXT = ROOT / "firmware/common/text/src"
# os_notices.h, the notice set the header and status page show (0005).
COMMON = ROOT / "firmware/common/src"
# Every source the two components' CMakeLists.txt build.
SOURCES = sorted((COMPONENT / "src").glob("*.cpp")) + sorted(TEXT.glob("*.cpp"))
# The size class whose r0 frames must not move.
GOLDEN_DIR = "400x300/r0"
# sha256 of each 400x300 r0 PBM, header and frame. The four settings popups
# moved when the Rotation row was added and again when the Language row was.
# Every frame that shows a reading moved when digits got fixed slots, the
# settings popups with them as the dashboard shows behind them. The
# dashboards, settings popups and status pages moved again when the PM2.5
# words and the status footer became the WHO 2021 steps (#184). Every other
# frame is the one the CrowPanel drew before the UI became shared.
GOLDEN = {
    "asleep-dark": "126b725c87cc81fadf7efd504174090c6fa87c82f162d6d5fbb9265f4ce91ca5",
    "asleep": "126b725c87cc81fadf7efd504174090c6fa87c82f162d6d5fbb9265f4ce91ca5",
    "chart-Humidity": "2c1b632abd234a05e5b0487dfdefbd18753a581e02f5067875ea625b341a03b9",
    "chart-PM1": "ff0864161d28824c37f25b68b95feda9ad8874730d6abf0fefa52ede1c89f936",
    "chart-PM10": "398c8abb98e6356f20fbdb7ae470574597ba749b23be00e7dc5f10e51fec3adc",
    "chart-PM2.5-dark": "ba1ae2aae4bf0090233076a03e352850025920e91c1867ab626b1afa70b7bed7",
    "chart-PM2.5": "2ae45dc3f64a5c04f52b582719a3b0c3f24f38d253f0dddf4dd23e688c932dab",
    "chart-PM4": "7c1d67992079c084101e277db2bd653dff61490de171bf4e97b4f4c3f9c67921",
    "chart-Temp": "48de46fa13230a67f9ee422cb6fa0a4723d5ebef6fd619eeed10177870c85f17",
    "chart-co2": "4a0314753a47f45a380756cf5daf017e03f7c93e9598ec046738eaa3adc14f3d",
    "chart-empty": "cb762aa7e3973f4e91cd317dafb79406e8703e38db2c325fee8e2103bc018b95",
    "chart-gap": "4b99e275ae6bf5250f6a6aa31f98f2528fdf5f9620188fe6c3ffb877a430b65d",
    "chart-restart-dark": "34ae15c7776f41b00c65b2516d785b796725cb93fb6eab742483d0342b40ced5",
    "chart-restart": "5ab5c199eacb02a1078b02f989c5c986c660073b2bafd3925f4f6ee554a0a816",
    "chart-warming": "500d28a2327c70507e2b404dd6ee514be0a7722b6cba8c9851cb26f5aa768e1f",
    "dashboard-bad-air": "510c6ec909683e721f69d406b50d31048c7c1293aefccfd3d991243c6382c55c",
    "dashboard-dark": "9a1151b24765adb6ee4e927661fb7462829b5096c53cf72a4afab047463eecf8",
    "dashboard-gap": "f2316185daedf2853a38b449c42eaf7576e8e7ec1e813435872e1ec011a18002",
    "dashboard-no-sensor": "fcbea4371dea810a9556bde5fc8dc8375514d1ed678de02d3ad1d2c0f37083b2",
    "dashboard-restart-dark": "510485e9e0e73b99d202f76659dc3c06ef6c24c72f3a0e9747e0a52660bac3ea",
    "dashboard-restart": "ed47b6ee26cab7cc0ad5771954342cab9a8ea70828d2c806a5478b99c73881d4",
    "dashboard-warming": "90dec131a399082b8dc061c3b7d3f028a669aa5ff547260927f38f9c5c4ae4de",
    "dashboard": "29ce2973307e3e11c620a99e693750f7b4ba755c03b22a90c1b959dac0ffc5a7",
    "pairing-dark": "d93fc4c58df213a0f03ee4c668743837d1782e44f9f093cbd018f43774e5f6a9",
    "pairing": "30c93f6ca15036d4add6f5bf5b36a1c034bb85a421df628d4fc14a69d804970e",
    "settings-edit-altitude": "d28985ec9b05db4ed153654d74afe62aa79d3caad6f6692200884bbca3ed4f6f",
    "settings-no-wifi-no-sensor": "5200df0044284590d2ff749c977a4f88ae702b866ad7afa3b0ba5921c71d379e",
    "settings-theme-dark": "b09abb2714883a9c7e70dbb382fbe47f22e4b29da0c7f83b8a3686af40e2f976",
    "settings": "51207aef3c9f96ede72c76a96c396e59545c95278f602a474fec34212670dda5",
    "status-dark": "4a9ba6e9e16814dc3f96ba707274b52a56f85eac448beba713f2bb733b0bd296",
    "status-fault": "b263f830b4b8331d76ceb39c92c15212562f7803611ca6a299832e1ed301d7e7",
    "status-warming": "202187864844563e0edcc702987c8cecb54011bded9b9d62f629af0ec9371058",
    "status": "f512b48a0793330d52f75f777c11b60b29c258edf1c570ad66067a52c1db281e",
    "storage-fault": "d4884180575902b99bef3df73a5727b46a11b245945b3c4136f3e4d296e4a3d9",
    "thing-id-fault": "3e6ffb8df4b7eb628ecac12c6bd22e96c45b6122e9f8a83a4059e331acf1b3ab",
    # No CrowPanel reports a battery, so it never draws these. They pin the
    # header battery icon a board with a PMIC adds.
    "chart-battery-empty": "fc602b5d2864e1896380ce975f888a8cef5630d71a2cb6de77237adb6c4fb33d",
    "dashboard-battery-dark": "741ba6c10e8c8bf46f1f1dbdfc9b299f1780e205c37bae2995b5a9326c8f4fc3",
    "dashboard-battery": "6b1b8341dd49c0718ca91ab735ccdd14a71ad164b8ca1fbc07127874f06e7daf",
    "dashboard-gap-battery": "9bd4bc0ed5eb973bfeb45364abde89766b45698533d03c1726f49d4411b77cc7",
    "status-battery-charging": "f69ff283c182a9064d3101c5f933ecaefec34e17280b7e47ffb51fd2fe033525",
    # The notices (decision record 0005), the header word and the footer line.
    "dashboard-notice-flash_fallback": "a550d6b9d3bd1185a3473b66cabfe420a307a307eac15db0ec23c57f84407b6e",
    "dashboard-notice-battery_low": "92341ce6bf3da5a736c532773b0fd11bcb4c89c427987c61a76b8d77c258f363",
    "dashboard-notice-hold_full": "c8965dc5163846c858c5f4d554d3570eb49dc7170b65a21ab1bf13579a46c599",
    "dashboard-notice-setup_needed": "63ef56c6569a7ba92a3f54753a9c1c8adbd422ee381cb35be3517d1c994b0254",
    "dashboard-notice-storage_stopped": "6f20ed906c838cefa209615c0e95f37ed8fb3884785ab5e66e2f9dfc82ec6782",
    "dashboard-notice-time_needed": "c4c3b907624377141854a0a8cdc56a9e66872695d514cd102ac585540fbd070f",
    "dashboard-notice-upload_stopped": "47871daccf1e5efbf7ff7e443af409164e030238fc15f93fca34d5018d31247c",
    "status-notice-flash_fallback": "2d4d7da3e278b2cc362c67e2d33e8690997ea83dec44f0798d6caefd737d2e0b",
    "status-notice-battery_low": "5dc811e69e5d4814826b169653e81928d5951ffc57eb56895bfe0ea3e53ddc0f",
    "status-notice-hold_full": "782d01a5e6965a702c635603b4319fad3be8757ffeb0599beb350e5dd8e86fbe",
    "status-notice-setup_needed": "26c41a3f1da3532cc388261ce568035f629d9e8ed95b18636a63848c1c0fc9cd",
    "status-notice-storage_stopped": "4bdc435dff527bc1eb276a4b452288cda39a332efbfc109bc589443eb76b2df5",
    "status-notice-time_needed": "0eeae87be5e99059f9e97f27b3f418708fbc7e8e206f22d4a8557a143dbcd5ab",
    "status-notice-upload_stopped": "df2eb711f24131b1aebc4f474db97bac397819060fc09c3603b5301cdbe8c2e2",
}
# A few Arabic 400x300 r0 frames, one of each kind of page, so a change to
# the bidi pass, the Arabic fonts or the mirroring shows up here.
AR_GOLDEN_DIR = "ar/400x300/r0"
AR_GOLDEN = {
    "chart-PM2.5": "ff9083d985159f88a8a835add40dae1b1371a6f9ef341581232fe3f87ac80304",
    "dashboard": "548275eb6f32b66617636cb13741f74a903296b330dadf2a6ff432ddbabca448",
    "settings": "f51ba73f7d03cd33525a6392a88d8fcb4e8221e5d62e1ba49db1de0a5ea30530",
    "status": "1795bc6a670fa971d523298d9217cabacc064d44a9ada6b00507d2a7f6269981",
}


def compile_one(main: Path, out: Path, sanitize: bool) -> None:
    command = ["clang++", CXX_STD, "-Wall", "-Wextra", "-Werror",
               "-Wshadow", "-Wconversion", "-Wno-sign-conversion",
               f"-I{COMPONENT / 'include'}", f"-I{TEXT}", f"-I{COMMON}", f"-I{LOGGER}", f"-I{BOARD_DISPLAY}", f"-I{BOARD_397}", str(main), *[str(s) for s in SOURCES],
               "-o", str(out)]
    if sanitize:
        command += ["-g", "-fsanitize=address,undefined",
                    "-fno-sanitize-recover=all"]
    subprocess.run(command, check=True)


def png_from_pbm(pbm: Path, png: Path, scale: int) -> None:
    data = pbm.read_bytes()
    # P4 header is three whitespace separated tokens then one byte.
    parts = data.split(maxsplit=3)
    if parts[0] != b"P4":
        raise SystemExit(f"{pbm} is not a binary PBM")
    width, height = int(parts[1]), int(parts[2])
    pixels = parts[3]
    stride = (width + 7) // 8
    rows = bytearray()
    for y in range(height):
        line = pixels[y * stride:(y + 1) * stride]
        if scale == 1:
            # PNG grey 1 bit, 1 is white, PBM 1 is black.
            row = b"\x00" + bytes(b ^ 0xFF for b in line)
            rows += row
            continue
        grey = bytearray()
        for x in range(width):
            black = line[x >> 3] & (0x80 >> (x & 7))
            grey += bytes([0 if black else 255]) * scale
        for _ in range(scale):
            rows += b"\x00" + grey
    depth = 1 if scale == 1 else 8
    w, h = width * scale, height * scale

    def chunk(kind: bytes, body: bytes) -> bytes:
        crc = zlib.crc32(kind + body) & 0xFFFFFFFF
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", crc)

    png.write_bytes(b"\x89PNG\r\n\x1a\n"
                    + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, depth, 0, 0, 0, 0))
                    + chunk(b"IDAT", zlib.compress(bytes(rows), 9))
                    + chunk(b"IEND", b""))


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument("--preview", action="store_true",
                        help="also render the page previews to PNG")
    parser.add_argument("--scale", type=int, default=2,
                        help="extra preview copies at this zoom, 1 to skip")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="os-epaper-ui-") as directory:
        tmp = Path(directory)
        test = tmp / "epaper-ui-test"
        compile_one(ROOT / "tools/epaper_ui_test.cpp", test, args.sanitize)
        subprocess.run([str(test)], check=True)
        preview = tmp / "epaper-ui-preview"
        compile_one(ROOT / "tools/epaper_ui_preview.cpp", preview, args.sanitize)
        frames = tmp / "frames"
        frames.mkdir()
        subprocess.run([str(preview), str(frames)], check=True,
                       stdout=subprocess.DEVNULL)
        check_golden(frames / GOLDEN_DIR, GOLDEN, GOLDEN_DIR, every=True)
        check_golden(frames / AR_GOLDEN_DIR, AR_GOLDEN, AR_GOLDEN_DIR,
                     every=False)
        if not args.preview:
            return
        for pbm in sorted(frames.rglob("*.pbm")):
            rel = pbm.relative_to(frames).with_suffix(".png")
            out = PREVIEW / rel
            out.parent.mkdir(parents=True, exist_ok=True)
            png_from_pbm(pbm, out, 1)
            # The zoomed copy only for the small class, 800 x 480 reads at 1x.
            if args.scale > 1 and "400x300" in rel.parts[:2]:
                zoom = PREVIEW / f"x{args.scale}" / rel
                zoom.parent.mkdir(parents=True, exist_ok=True)
                png_from_pbm(pbm, zoom, args.scale)
            print(out)


def check_golden(directory: Path, golden: dict[str, str], label: str,
                 every: bool) -> None:
    """Hash the frames in `directory` against `golden`. With `every` a frame
    missing from `golden` fails too, without it only the named ones count."""
    got = {p.stem: hashlib.sha256(p.read_bytes()).hexdigest()
           for p in directory.glob("*.pbm")}
    names = golden.keys() | got.keys() if every else golden.keys()
    failures = []
    for name in sorted(names):
        want = golden.get(name)
        have = got.get(name)
        if want != have:
            failures.append(f"  {name}: want {want} got {have}")
    if failures:
        raise SystemExit(f"{label} frames moved:\n" + "\n".join(failures))
    print(f"epaper ui goldens, {len(golden)} frames at {label} match")


if __name__ == "__main__":
    main()
