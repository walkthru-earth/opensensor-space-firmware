#!/usr/bin/env bash
# Host gate shared by local runs and CI. Run it as `pixi run gate`.
#
# Every task below is an existing pixi task, run with its sanitizer flag when
# the script supports one. Tasks that need a board, a serial port, Bluetooth,
# a LAN peer or the ESP-IDF SDK are deliberately absent. The SDK builds run in
# the CI board job instead.
#
# Two network uses remain. The tests that build the pinned embedded-h3-location
# library (tools/h3_library.py) clone its tag from GitHub the first time, into
# the user cache, and check the clone against the commit in the board locks.
# Later runs with that cache need no network. upload-catalog-test does the same
# for stac-opensensor (tools/stac_spec.py), whose npm packages also come from
# the npm registry the first time, checked by the hashes in its lock file.
#
# Each task runs under GNU timeout from the pixi coreutils pin. A task that
# outlives OS_GATE_TASK_TIMEOUT seconds (default 300) is stopped, reported as
# TIMEOUT by name, and killed 10 s later if it ignores SIGTERM. Anything left
# in the task's process group is then killed, so no stray process outlives it.
#
# CI splits the list into the shards in tools/gate_shards.txt and runs them
# as parallel jobs. A local run with no --shard runs every task in list order.
#
# Usage: tools/gate.sh [--keep-going] [--shard N/M]
#   --keep-going  run every task and report all failures at the end
#   --shard N/M   run only shard N of the M shards in tools/gate_shards.txt,
#                 in list order. M must equal the number of shards there.
set -uo pipefail

usage() {
  printf 'usage: %s [--keep-going] [--shard N/M]\n' "$0" >&2
  exit 2
}
keep_going=0
shard=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --keep-going) keep_going=1 ;;
    --shard)
      [[ $# -ge 2 ]] || usage
      shard=$2
      shift
      ;;
    --shard=*) shard=${1#--shard=} ;;
    *) usage ;;
  esac
  shift
done

tasks=(
  # Formatting and static diagnostics
  "fmt-check"
  "lint"
  # Writer, reader, schema and dictionary contracts
  "common-test"
  "json-test"
  "sha256-test"
  "parquet-test --sanitize"
  "geoparquet-test --sanitize"
  "reader-test"
  "rebuild-partial-test --sanitize"
  "bench-power-cut-test"
  "analyze-discharge-test"
  "size-survey-test"
  "compact-test --sanitize"
  # Catalog documents of a store on a fake S3 server
  "upload-catalog-test"
  "size-report-test"
  "ota-slot-check-test"
  # LAN OTA rules, boot self test and core dump readback (#40)
  "ota-transfer-test"
  "boot-self-test-test"
  "coredump-read-test"
  "compile-dialect-test"
  "repro-paths-test"
  # ESP-IDF Python build tools lock (#176)
  "idf-python-lock-test"
  "stack-budget-test"
  "board-conditionals-test"
  "retired-names-test"
  # Versions in current docs match the code (#111)
  "version-drift-test"
  "contract-copies-test"
  "component-pins-test"
  # Local signing key guard and sign task, throwaway keys only
  "secrets-check-test"
  # Read-only esptool and espefuse wrappers (#258)
  "esp-read-test"
  "release-sign-test"
  "release-workflow-test"
  "release-identity-test"
  # Merged first flash image against every board layout, and its backup guard
  "first-flash-test"
  "telemetry-contract-test --sanitize"
  "waveshare-contract-test --sanitize"
  "crowpanel-contract-test --sanitize"
  "epaper397-contract-test --sanitize"
  "four-board-files-test"
  "column-semantics-test"
  "board-template-check-test"
  "published-templates-test"
  "plugin-contract-test"
  "sensor-module-test"
  "pinned-uris-test"
  # Sensor drivers on fake buses
  "pms-frame-test"
  "pms-wake-test"
  "ltr553-test"
  "max17048-test"
  "sen6x-test"
  # Shared e-paper UI on host, CrowPanel goldens, and its baked fonts
  "epaper-ui-test"
  "epd-bus-test"
  "epaper-fonts-test"
  # Shared text, Arabic shaping and bidi, strings and baked Arabic fonts
  "text-test"
  "text-fonts-test"
  # Battery health states and thresholds
  "battery-health-test"
  # Uploader signer, STS, policy, ledger and session on fakes (#81)
  # One test in two tasks, half of the mutations each, to stay in the task limit
  "upload-test"
  "upload-mutations-test"
  # Archive, transport and radio policy fixtures
  "archive-sync-test"
  "control-sync-test"
  "disconnect-test"
  "frame-ring-test"
  "ble-policy-test"
  "ble-advert-test"
  "ble-sync-test"
  "client-test"
  "wifi-link-test"
  # Settings, time and location
  "config-test"
  "network-time-test"
  "location-test"
  "h3-polygon-test"
  "stac-item-test"
  "stac-collection-test"
  "stac-markdown-test"
  "document-room-test"
  "gnss-test"
  # Logger lifecycle, storage and persistence
  "debug-log-test"
  "coredump-report-test"
  "flash-volume-test"
  "logger-work-queue-test"
  "logger-watchdog-test"
  "logger-bench-stall-test"
  "logger-codec-store-test"
  "logger-encoding-test"
  "logger-status-test"
  "logger-rotation-test"
  "logger-slot-names-test"
  "logger-run-test"
  "logger-footer-test"
  "logger-directory-test"
  "logger-list-since-test"
  "logger-archive-reset-test"
  "logger-provision-test"
  "privacy-test"
  "logger-live-test"
  "logger-power-test"
  "notices-test"
  "logger-hold-test"
  "logger-export-test"
  "storage-governor-test"
  "logger-flash-fallback-test"
  "crc-cache-test"
  "sd-transfer-buffer-test"
  # Offline backup publication with a fake esptool
  "backup-test"
  # Board registry, board.json failure modes and board list drift
  "boards-test"
  # Serial capture send-on-cue with a fake port
  "capture-serial-test"
  # CI shard map of this list and the CI matrix
  "gate-shards-test"
)

# Every *-test task in pixi.toml runs here unless it needs the ESP-IDF SDK.
# Fail before running anything if a new test task was added to pixi.toml but
# not to this list, so CI cannot silently skip it.
sdk_tasks=" connectivity-build-test logger-build-test "
listed=" ${tasks[*]%% *} "
unlisted=()
while read -r name; do
  if [[ "${sdk_tasks}" != *" ${name} "* && "${listed}" != *" ${name} "* ]]; then
    unlisted+=("${name}")
  fi
done < <(sed -n 's/^\([a-z0-9-]*-test\) = .*/\1/p' "$(dirname "$0")/../pixi.toml")
if [[ ${#unlisted[@]} -gt 0 ]]; then
  printf '!!! pixi test tasks missing from tools/gate.sh, %s\n' "${unlisted[*]}" >&2
  exit 1
fi

# Every task belongs to exactly one CI shard. Check it on every run, sharded
# or not, so a local gate catches a task CI would skip or run twice.
shard_file="$(dirname "$0")/gate_shards.txt"
if [[ ! -r "${shard_file}" ]]; then
  printf '!!! cannot read %s\n' "${shard_file}" >&2
  exit 1
fi
shard_report="$(printf '%s\n' "${tasks[@]%% *}" | awk -v file="${shard_file}" '
  BEGIN {
    count = 0
    while ((getline line < file) > 0) {
      n++
      sub(/#.*/, "", line)
      if (line ~ /^[[:space:]]*$/) continue
      if (split(line, f) != 3 || f[1] !~ /^[1-9][0-9]*$/ || f[3] !~ /^[0-9]+$/) {
        print "problem line " n " is not <shard> <task> <seconds>"
        continue
      }
      if (f[2] in owner) print "problem " f[2] " is in shard " owner[f[2]] " and shard " f[1]
      else owner[f[2]] = f[1]
      used[f[1] + 0] = 1
      if (f[1] + 0 > count) count = f[1] + 0
    }
  }
  {
    listed[$1] = 1
    if (!($1 in owner)) print "problem " $1 " is in no shard"
  }
  END {
    for (t in owner) if (!(t in listed)) print "problem " t " is in a shard but not in the gate"
    for (i = 1; i <= count; i++) if (!(i in used)) print "problem shard " i " is empty"
    print "count " count
    for (t in owner) print "task " owner[t] " " t
  }')"
shard_problems="$(sed -n 's/^problem //p' <<<"${shard_report}")"
if [[ -n "${shard_problems}" ]]; then
  printf '!!! %s does not match the gate task list\n%s\n' "${shard_file}" "${shard_problems}" >&2
  exit 1
fi
shard_count="$(sed -n 's/^count //p' <<<"${shard_report}")"

if [[ -n "${shard}" ]]; then
  if [[ ! "${shard}" =~ ^([1-9][0-9]*)/([1-9][0-9]*)$ ]]; then
    printf '!!! --shard takes N/M, got %s\n' "${shard}" >&2
    exit 2
  fi
  shard_index=${BASH_REMATCH[1]}
  shard_total=${BASH_REMATCH[2]}
  if [[ ${shard_total} -ne ${shard_count} || ${shard_index} -gt ${shard_total} ]]; then
    printf '!!! --shard %s, but %s has %s shards\n' "${shard}" "${shard_file}" "${shard_count}" >&2
    exit 2
  fi
  in_shard=" $(sed -n "s/^task ${shard_index} //p" <<<"${shard_report}" | tr '\n' ' ') "
  selected=()
  for entry in "${tasks[@]}"; do
    if [[ "${in_shard}" == *" ${entry%% *} "* ]]; then
      selected+=("${entry}")
    fi
  done
  tasks=("${selected[@]}")
  printf '==> gate shard %s, %d tasks\n' "${shard}" "${#tasks[@]}"
fi

task_timeout=${OS_GATE_TASK_TIMEOUT:-300}
group=""
# The task group is not the terminal's foreground group, so Ctrl-C and a CI
# cancel reach only this script. Pass them on to the running task.
stop() {
  if [[ -n "${group}" ]]; then
    kill -TERM -- "-${group}" 2>/dev/null || true
  fi
  printf '\n!!! gate interrupted\n' >&2
  exit 130
}
trap stop INT TERM
passed=()
failed=()
started=${SECONDS}
for entry in "${tasks[@]}"; do
  read -r -a task <<<"${entry}"
  printf '\n==> pixi run %s\n' "${entry}"
  task_start=${SECONDS}
  # GNU timeout leads its own process group, so its PID is the group ID.
  timeout --kill-after=10 "${task_timeout}" pixi run "${task[@]}" &
  group=$!
  wait "${group}"
  status=$?
  # timeout exits as soon as pixi does. A grandchild forked while SIGTERM was
  # in flight would outlive it, so sweep the whole group before moving on.
  kill -KILL -- "-${group}" 2>/dev/null || true
  if [[ ${status} -eq 0 ]]; then
    passed+=("${entry} ($((SECONDS - task_start))s)")
  else
    # GNU timeout exits 124 after SIGTERM and 137 after the follow-up SIGKILL.
    if [[ ${status} -eq 124 || ${status} -eq 137 ]]; then
      failed+=("${entry} (TIMEOUT after ${task_timeout}s)")
    else
      failed+=("${entry} (exit ${status})")
    fi
    printf '\n!!! FAILED: pixi run %s, %s\n' "${entry}" "${failed[${#failed[@]}-1]}" >&2
    if [[ ${keep_going} -eq 0 ]]; then
      break
    fi
  fi
done

printf '\n==> gate summary%s, %d passed, %d failed, %ds\n' \
  "${shard:+ shard ${shard}}" "${#passed[@]}" "${#failed[@]}" "$((SECONDS - started))"
for entry in ${passed[@]+"${passed[@]}"}; do printf '  ok    %s\n' "${entry}"; done
for entry in ${failed[@]+"${failed[@]}"}; do printf '  FAIL  %s\n' "${entry}"; done
if [[ ${#failed[@]} -gt 0 ]]; then
  exit 1
fi
