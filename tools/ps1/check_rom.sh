#!/bin/bash
# P00: verify the user's ROM against the tracked NitroFS hash manifest (hashes only, no ROM bytes).
#
#   tools/ps1/check_rom.sh ROM [--manifest PATH]
#
# Exit 0 only when every named file matches; 2 for a missing, wrong-identity, malformed or
# mismatched input. See tools/ps1/check_rom.py.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
exec python3 "$here/check_rom.py" "$@"
