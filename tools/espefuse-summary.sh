#!/usr/bin/env bash
# Read-only espefuse wrapper for the pixi efuse task. espefuse runs every
# command on its line in turn, so only the connection options below are
# forwarded and summary is the one command (#258). Never write eFuses.
set -euo pipefail

# shellcheck source=tools/esp-read-options.sh
source "$(dirname "${BASH_SOURCE[0]}")/esp-read-options.sh"
check_read_options "$0" "--port -p --baud -b --before --chip -c" "--debug -d" "$@"

# espefuse requires global options such as --port before the subcommand.
exec python -m espefuse "$@" summary
