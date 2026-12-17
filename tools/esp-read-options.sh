# Sourced by tools/esptool-read.sh and tools/espefuse-summary.sh, never run.
# Checks the options a read-only wrapper forwards, so a caller cannot slip a
# write command in (#258). espefuse runs every command named on its line in
# turn, and esptool takes the first word that is not an option as its
# command, so one stray word could turn a read into a write.
#
# check_read_options TOOL VALUE_OPTIONS FLAG_OPTIONS ARGS...
#   VALUE_OPTIONS and FLAG_OPTIONS are space separated option names. A value
#   option takes the next word, or an attached =VALUE for a long name. Any
#   other word prints the refusal and exits 2.
check_read_options() {
  local tool="$1" values="$2" flags="$3"
  shift 3
  while (($#)); do
    local word="$1" name="${1%%=*}"
    shift
    if [[ " ${values} " == *" ${name} "* ]]; then
      if [[ "${word}" == --*=* ]]; then
        continue
      fi
      if [[ "${word}" == *=* ]] || (($# == 0)); then
        printf '%s: option %s needs a value\n' "${tool}" "${name}" >&2
        exit 2
      fi
      shift
    elif [[ "${word}" != *=* && " ${flags} " == *" ${word} "* ]]; then
      continue
    else
      printf '%s: refusing %q, this wrapper is read-only. It forwards only %s %s\n' \
        "${tool}" "${word}" "${values}" "${flags}" >&2
      exit 2
    fi
  done
}
