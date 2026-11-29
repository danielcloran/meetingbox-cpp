#!/bin/bash
# Bazel wrapper. odaslive and timebox_mcp are in the runfiles.
set -euo pipefail
cd "$(dirname "$0")"
exec python3 replay_sst.py "$@"
