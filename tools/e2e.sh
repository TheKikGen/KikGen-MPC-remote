#!/usr/bin/env bash
# End-to-end check: mock server + headless viewer, then validate the outputs.
# usage: e2e.sh <kikgen-mpc-remote> <mock_server> <output-dir> [ffprobe]
set -euo pipefail
VIEWER=${1:?viewer binary}
MOCK=${2:?mock server binary}
OUT=${3:-/tmp/mpc-e2e}
FFPROBE=${4:-ffprobe}
mkdir -p "$OUT"
rm -f "$OUT/frame.png" "$OUT/clip.mov" "$OUT/server.log" "$OUT/viewer.log"

"$MOCK" --frames 90 --fps 30 > "$OUT/server.log" 2>&1 &
MOCK_PID=$!
trap 'kill $MOCK_PID 2>/dev/null || true' EXIT
for _ in $(seq 1 50); do
  PORT=$(sed -n 's/^port=//p' "$OUT/server.log" | head -1)
  [ -n "${PORT:-}" ] && break
  sleep 0.1
done
if [ -z "${PORT:-}" ]; then echo "mock server did not start" >&2; exit 1; fi

MPC_SETTINGS_PATH="$OUT/settings.ini" "$VIEWER" --headless --host 127.0.0.1 --port "$PORT" \
  --password secret --frames 10 --screenshot "$OUT/frame.png" --record "$OUT/clip.mov" \
  --timeout 10000 > "$OUT/viewer.log" 2>&1
grep -q '^connected=1' "$OUT/viewer.log" || { echo "not connected" >&2; cat "$OUT/viewer.log"; exit 1; }
FRAMES=$(sed -n 's/^frames=//p' "$OUT/viewer.log" | head -1)
[ -n "${FRAMES:-}" ] && [ "$FRAMES" -ge 10 ] || { echo "did not receive 10 frames" >&2; cat "$OUT/viewer.log"; exit 1; }

PNG_W=$("$FFPROBE" -v error -select_streams v:0 -show_entries stream=width -of csv=p=0 "$OUT/frame.png")
[ "$PNG_W" = "320" ] || { echo "unexpected PNG width: $PNG_W" >&2; exit 1; }

VIDEO=$("$FFPROBE" -v error -select_streams v:0 -show_entries stream=codec_name -of csv=p=0 "$OUT/clip.mov")
[ "$VIDEO" = "mjpeg" ] || { echo "unexpected video codec: $VIDEO" >&2; exit 1; }
AUDIO=$("$FFPROBE" -v error -select_streams a:0 -show_entries stream=codec_name -of csv=p=0 "$OUT/clip.mov")
[ "$AUDIO" = "pcm_s16le" ] || { echo "unexpected audio codec: $AUDIO" >&2; exit 1; }

echo "e2e OK: port=$PORT frames=$FRAMES png=320 wide video=$VIDEO audio=$AUDIO"
