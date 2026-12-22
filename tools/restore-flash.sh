#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
board=""
port=""
image=""
mac=""
check_mac=0
while [[ $# -gt 0 ]]; do
  case "$1" in
    --board) board="${2:-}"; shift 2 ;;
    --port) port="${2:-}"; shift 2 ;;
    # Optional. Write only to the board with this MAC (#45).
    --mac) mac="${2:-}"; check_mac=1; shift 2 ;;
    --*) printf 'unknown option: %s\n' "$1" >&2; exit 2 ;;
    *)
      if [[ -n "${image}" ]]; then
        printf 'only one backup image may be restored\n' >&2
        exit 2
      fi
      image="$1"; shift ;;
  esac
done
if [[ -z "${board}" || -z "${port}" || -z "${image}" ]]; then
  printf 'usage: %s --board <board> --port <checked-port> [--mac <aa:bb:cc:dd:ee:ff>] backup/<matching-file>.bin\n' "$0" >&2
  python "${repo_root}/tools/boards.py" list >&2 || true
  exit 2
fi
# Any name of a board.json board (#141). The image name starts with one of
# the board's backup prefixes, cores3-flash-*.bin included for CoreS3.
assignments="$(python "${repo_root}/tools/boards.py" resolve -- "${board}")"
eval "${assignments}"
matched=0
for prefix in ${backup_prefixes}; do
  case "$(basename "${image}")" in
    "${prefix}"-flash-*.bin) matched=1 ;;
  esac
done
if [[ "${matched}" != 1 ]]; then
  printf 'backup name does not match board %s, expected one of %s followed by -flash-*.bin: %s\n' \
    "${board}" "${backup_prefixes}" "${image}" >&2
  exit 2
fi
# A complete image is exactly the board's registered tooling.flash_bytes.
if [[ ! -f "${image}" || "$(wc -c <"${image}" | tr -d " ")" != "${flash_bytes}" ]]; then
  printf 'expected a complete %s-byte image: %s\n' "${flash_bytes}" "${image}" >&2
  exit 2
fi
# The MAC check and the write share one connection there, so no other board can
# take the port in between.
if [[ "${check_mac}" == 1 ]]; then
  case "${image}" in /*) ;; *) image="${PWD}/${image}" ;; esac
  exec python "${repo_root}/tools/first_flash.py" restore --board "${board}" --port "${port}" --mac "${mac}" "${image}"
fi
# Keep the transport at esptool's default speed. The checked port and image
# remain explicit because this operation overwrites the entire flash.
exec python -m esptool --chip esp32s3 --port "${port}" write-flash 0 "${image}"
