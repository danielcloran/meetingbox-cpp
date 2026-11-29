#!/usr/bin/env bash
# Bazel runs this file. The Python test and the feeder are data deps.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
if [[ ! -f "${here}/test_talker_e2e.py" ]]; then
  root="${RUNFILES_DIR:-${TEST_SRCDIR:-}}"
  for workspace in meetingbox _main; do
    candidate="${root}/${workspace}/tools/talker_feeder"
    if [[ -f "${candidate}/test_talker_e2e.py" ]]; then
      here="${candidate}"
      break
    fi
  done
fi
exec python3 "${here}/test_talker_e2e.py"
