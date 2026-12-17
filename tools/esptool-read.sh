#!/usr/bin/env bash
# Read-only esptool wrapper for the pixi chip, flash-id and mac tasks.
# Only the three read commands below run, and only with the global options
# listed here, so nothing on the command line can reach a write (#258).
set -euo pipefail

usage() {
  printf 'usage: %s {chip-id|flash-id|read-mac} [--port P] [--baud B] [--before R] [--after R] ' "$0" >&2
  printf '[--connect-attempts N] [--port-filter F] [--no-stub] [--trace] [--verbose] [--silent]\n' >&2
}

command_name="${1:-}"
case "${command_name}" in
  chip-id | flash-id | read-mac) ;;
  "")
    usage
    exit 2
    ;;
  *)
    printf '%s: refusing esptool command %q, this wrapper runs only chip-id, flash-id and read-mac\n' \
      "$0" "${command_name}" >&2
    exit 2
    ;;
esac
shift

# shellcheck source=tools/esp-read-options.sh
source "$(dirname "${BASH_SOURCE[0]}")/esp-read-options.sh"
check_read_options "$0" \
  "--port -p --baud -b --before --after -a --connect-attempts --port-filter" \
  "--no-stub --trace -t --verbose -v --silent -s" \
  "$@"

# esptool 5 requires global options such as --port before the subcommand.
exec python -m esptool --chip esp32s3 "$@" "${command_name}"
