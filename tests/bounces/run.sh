#!/bin/bash
# Limits per bounce type (PERFPLAN P13): see check.py.
#
#   OUT=<work dir> PBRT=<punkray> tests/bounces/run.sh [punkray's options]
set -euo pipefail
python3 "$(dirname "$0")/check.py" "${OUT:?set OUT}" "${PBRT:-punkray}" "$@"
