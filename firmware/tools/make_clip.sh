#!/usr/bin/env bash
# Convert any audio file (mp3, m4a, ogg, wav...) to the format the band plays:
# WAV, 16-bit PCM, mono, 16 kHz, with loudness normalised.
#
#   ./tools/make_clip.sh my_voice.m4a 0        -> data/clips/0.wav
#
# Then flash all clips with:  pio run -t uploadfs
set -euo pipefail
if [ $# -ne 2 ]; then
  echo "usage: $0 <input-audio> <clip-id 0-31>" >&2
  exit 1
fi
in="$1"; id="$2"
if ! [[ "$id" =~ ^[0-9]+$ ]] || [ "$id" -gt 31 ]; then
  echo "clip id must be 0-31" >&2; exit 1
fi
here="$(cd "$(dirname "$0")/.." && pwd)"
out="$here/data/clips/$id.wav"
mkdir -p "$(dirname "$out")"
ffmpeg -hide_banner -loglevel error -y -i "$in" \
  -af "silenceremove=start_periods=1:start_threshold=-45dB,loudnorm=I=-14:TP=-1.5" \
  -ac 1 -ar 16000 -sample_fmt s16 -map_metadata -1 "$out"
echo "wrote $out ($(stat -c%s "$out" 2>/dev/null || stat -f%z "$out") bytes)"
