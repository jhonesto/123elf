#!/usr/bin/env bash
set -euo pipefail

# Map macOS/modern TERM values to a keymap built into 123elf if needed
TERM_VAL="${TERM:-xterm-256color}"
case "$TERM_VAL" in
  xterm*|vt100|rxvt-unicode*|screen.xterm-256color)
    ;;
  *)
    TERM_VAL="xterm-256color"
    ;;
esac

exec docker run --rm -it \
  --platform linux/386 \
  -e "TERM=${TERM_VAL}" \
  -v "$(pwd):/work" \
  -w /work \
  123elf:latest "$@"
