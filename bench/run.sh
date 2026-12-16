#!/usr/bin/env bash
# bench/run.sh — one-command cross-language perf run (WI-0051).
set -euo pipefail
cd "$(dirname "$0")/.."
OXL="${OXL:-$PWD/target/oxl}"
export OXL
exec python3 bench/run.py "$@"
