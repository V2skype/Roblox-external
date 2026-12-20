#!/usr/bin/env bash
# Merge-decrypt collector loop for Matcha.
#
# The protector decrypts .text pages lazily, so coverage only grows while the
# feature whose page is ciphertext actually runs. This loop merges the live
# image every INTERVAL seconds for DURATION seconds and appends to the log,
# so a page that opens mid-session is never lost when the process closes.
#
#   tools/matcha_merge_loop.sh [pid] [minutes]
#   pid defaults to the running app.exe; minutes defaults to 20.

set -u
cd "$(dirname "$0")/.." || exit 1

OUT=matcha_live
LOG=$OUT/merge_loop.log
INTERVAL=10
mkdir -p "$OUT"

if [ "${1:-}" != "" ]; then
  PID=$1
else
  PID=$(tasklist //FI "IMAGENAME eq app.exe" //FO CSV //NH 2>/dev/null \
        | head -1 | cut -d, -f2 | tr -d '"')
fi
MINUTES=${2:-20}

if [ -z "${PID:-}" ] || [ "$PID" = "0" ]; then
  echo "$(date +%H:%M:%S) no app.exe running" >> "$LOG"
  exit 1
fi

END=$(( $(date +%s) + MINUTES * 60 ))
echo "$(date +%H:%M:%S) loop start pid=$PID interval=${INTERVAL}s duration=${MINUTES}m" >> "$LOG"

while [ "$(date +%s)" -lt "$END" ]; do
  if ! tasklist //FI "PID eq $PID" //NH 2>/dev/null | grep -qi "app.exe"; then
    echo "$(date +%H:%M:%S) pid $PID gone, loop stop" >> "$LOG"
    exit 0
  fi
  RES=$(python tools/dump_matcha.py "$PID" app.exe "$OUT" 2>&1 \
        | grep -E "pages upgraded this run" | head -1)
  echo "$(date +%H:%M:%S) $RES" >> "$LOG"
  sleep "$INTERVAL"
done
echo "$(date +%H:%M:%S) loop end" >> "$LOG"
