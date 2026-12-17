# Sourced by tools/esptool-read.sh and tools/espefuse-summary.sh, never run.
# Checks the options a read-only wrapper forwards, so a caller cannot slip a
# write command in (#258). espefuse runs every command named on its line in
# turn, esptool takes the first word that is not an option as its command, and
# both expand any word that starts with @ into the words of that file before
# they parse (expand_file_arguments in esptool and espefuse 5.6.0). So one
# stray word, a word with a space in it or an @ file could each turn a read
# into a write.
#
# check_read_options TOOL VALUE_OPTIONS FLAG_OPTIONS ARGS...
#   VALUE_OPTIONS and FLAG_OPTIONS are space separated option names, split
#   into arrays and matched word for word. A value option takes the next word,
#   or an attached =VALUE for a long name, and the value must have the shape
#   read_option_value_ok expects. Any other word, any word that starts with @
#   and any word with white space or a control character prints the refusal
#   and exits 2.

# read_option_value_ok NAME VALUE. True when VALUE is a plain value for NAME.
read_option_value_ok() {
  local name="$1" value="$2"
  local port_re='^(/dev/[A-Za-z0-9._/-]+|COM[0-9]+|(rfc2217|socket)://[A-Za-z0-9._-]+(:[0-9]+)?)$'
  local number_re='^-?[0-9]+$'
  local word_re='^[a-z0-9][a-z0-9-]*$'
  local filter_re='^[a-z]+=[A-Za-z0-9._:-]+$'
  case "${name}" in
    --port | -p) [[ "${value}" =~ ${port_re} ]] ;;
    --baud | -b | --connect-attempts) [[ "${value}" =~ ${number_re} ]] ;;
    --before | --after | -a | --chip | -c) [[ "${value}" =~ ${word_re} ]] ;;
    --port-filter) [[ "${value}" =~ ${filter_re} ]] ;;
    *) return 1 ;;
  esac
}

check_read_options() {
  local tool="$1"
  local -a values flags
  read -r -a values <<<"$2"
  read -r -a flags <<<"$3"
  shift 3
  local word name value allowed kind
  while (($#)); do
    word="$1"
    shift
    if [[ "${word}" == @* || "${word}" == *[[:space:][:cntrl:]]* ]]; then
      printf '%s: refusing %q, an @ file or a word with white space could carry a write command\n' \
        "${tool}" "${word}" >&2
      exit 2
    fi
    name="${word%%=*}"
    kind=""
    for allowed in "${values[@]}"; do
      [[ "${name}" == "${allowed}" ]] && kind=value
    done
    for allowed in "${flags[@]}"; do
      [[ "${word}" == "${allowed}" ]] && kind=flag
    done
    case "${kind}" in
      flag) continue ;;
      value)
        if [[ "${word}" == --*=* ]]; then
          value="${word#*=}"
        elif [[ "${word}" == *=* ]] || (($# == 0)); then
          printf '%s: option %s needs a value\n' "${tool}" "${name}" >&2
          exit 2
        else
          value="$1"
          shift
        fi
        if ! read_option_value_ok "${name}" "${value}"; then
          printf '%s: refusing %q as the value of %s, it is not a plain value for that option\n' \
            "${tool}" "${value}" "${name}" >&2
          exit 2
        fi
        ;;
      *)
        printf '%s: refusing %q, this wrapper is read-only. It forwards only %s %s\n' \
          "${tool}" "${word}" "${values[*]}" "${flags[*]}" >&2
        exit 2
        ;;
    esac
  done
}
