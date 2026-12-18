#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Runs the one-time Music.app 4-HWBP FairPlay swap on an Intel x86_64 macOS 15.8.3
# host/VM (SIP disabled) and fixes output ownership so scp/ssh can pull the captured
# diversity-bag and keybag without hitting root-only 0600 Permission denied errors.

set -euo pipefail

REPO_DIR="${HOME}/nx789j-hakios-ios26"
KBSYNC="/tmp/fpd_test/nx_kb_tx2.bin"
OUT_DIR="/tmp/fpd_test/captured_swap"
TIMEOUT_SEC=300

usage() {
  cat <<'EOF'
Usage: scripts/fairplay-relay-swap.sh [options]

Options:
  --repo DIR       Path to nx789j-hakios-ios26 checkout (default: ~/nx789j-hakios-ios26)
  --kbsync FILE    Path to phone-generated arm64e tx=2 kbsync (default: /tmp/fpd_test/nx_kb_tx2.bin)
  --out-dir DIR    Directory for captured bags (default: /tmp/fpd_test/captured_swap)
  --timeout SEC    lldb capture timeout in seconds (default: 300)
  -h, --help       Show this help
EOF
}

while [ $# -gt 0 ]; do
  case "$1" in
    --repo) REPO_DIR="$2"; shift 2 ;;
    --kbsync) KBSYNC="$2"; shift 2 ;;
    --out-dir) OUT_DIR="$2"; shift 2 ;;
    --timeout) TIMEOUT_SEC="$2"; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "Unknown option: $1" >&2; usage >&2; exit 2 ;;
  esac
done

SWAP_PY="${REPO_DIR}/scripts/fairplay/vm_catch_swap.py"
if [ ! -f "$SWAP_PY" ]; then
  echo "ERROR: vm_catch_swap.py not found at $SWAP_PY" >&2
  exit 1
fi
if [ ! -f "$KBSYNC" ]; then
  echo "ERROR: kbsync not found at $KBSYNC" >&2
  exit 1
fi
KB_LEN="$(wc -c < "$KBSYNC" | tr -d ' ')"
if [ "$KB_LEN" != "212" ]; then
  echo "ERROR: expected 212-byte tx=2 kbsync, got $KB_LEN bytes ($KBSYNC)" >&2
  exit 1
fi

MUSIC_PID="$(pgrep -x Music | head -n 1 || true)"
if [ -z "$MUSIC_PID" ]; then
  echo "ERROR: Music.app is not running. Launch Music.app signed into your Apple ID first." >&2
  exit 1
fi

MY_UID="$(id -u)"
MY_GID="$(id -g)"

# Pitfall fix: clear stale files so wildcards only match this run's bags.
sudo rm -rf "$OUT_DIR"
mkdir -p "$OUT_DIR"

echo "Attaching to Music PID=$MUSIC_PID (timeout=${TIMEOUT_SEC}s)..."
echo "Once RUNNING (4 HWBPs active) appears, click Account -> Authorizations -> Authorize This Computer..."
sudo /usr/bin/python3 "$SWAP_PY" "$MUSIC_PID" \
  --kbsync "$KBSYNC" \
  --out-dir "$OUT_DIR" \
  --timeout "$TIMEOUT_SEC"

# Pitfall fix: vm_catch_swap.py runs under sudo and writes 0600 root-owned files,
# which blocks scp from pulling them as the normal macOS user.
sudo chown -R "${MY_UID}:${MY_GID}" "$OUT_DIR"
chmod 600 "$OUT_DIR"/*.bin 2>/dev/null || true

DIV="$(ls -1 "$OUT_DIR"/swap_divbag_*.bin 2>/dev/null | tail -n 1 || true)"
KB="$(ls -1 "$OUT_DIR"/swap_keybag_*.bin 2>/dev/null | tail -n 1 || true)"
if [ -z "$DIV" ] || [ -z "$KB" ]; then
  echo "ERROR: missing captured swap_divbag_*.bin or swap_keybag_*.bin in $OUT_DIR" >&2
  exit 1
fi

cp -f "$DIV" "$OUT_DIR/server_div.bin"
cp -f "$KB" "$OUT_DIR/server_kb.bin"
chmod 600 "$OUT_DIR/server_div.bin" "$OUT_DIR/server_kb.bin"
ls -la "$OUT_DIR/server_div.bin" "$OUT_DIR/server_kb.bin"
echo "FAIRPLAY_RELAY_SWAP_OK div=$OUT_DIR/server_div.bin kb=$OUT_DIR/server_kb.bin"
