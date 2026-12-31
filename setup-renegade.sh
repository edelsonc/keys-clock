#!/usr/bin/env bash
# Installs the Keys cam relay on a Renegade (or any 64-bit Debian/Ubuntu/Armbian
# machine) so it starts at boot. Run from this folder:
#   bash setup-renegade.sh           Viva The Keys fish cam
#   bash setup-renegade.sh coral     Coral City Camera, Miami
#   bash setup-renegade.sh URL       any other YouTube live link
# Run it again any time to switch cams. To update later:  bash update-renegade.sh
# Undo:  sudo systemctl disable --now keys-stream; sudo rm /etc/systemd/system/keys-stream.service; rm -rf ~/keys-stream
set -euo pipefail
cd "$(dirname "$0")"

CAM="${1:-}"
[ "$CAM" != coral ] || CAM="https://www.youtube.com/watch?v=7i8ARjIeM2k"
case "$CAM" in
  ""|http://*|https://*|rtsp://*) ;;
  *) echo "Unknown cam: $CAM (use nothing, coral, or a full link)"; exit 1 ;;
esac
CAM_ARG=""
[ -z "$CAM" ] || CAM_ARG=" \"${CAM//%/%%}\""     # systemd treats % specially

[ "$(id -u)" -ne 0 ] || { echo "Run this as your normal user, not root (it asks for sudo when needed)."; exit 1; }
case "$(dpkg --print-architecture)" in
  arm64|amd64) ;;
  *) echo "This needs a 64-bit OS; this one is $(dpkg --print-architecture)."; exit 1 ;;
esac

sudo apt-get update
sudo apt-get install -y ffmpeg python3-venv curl
python3 -c 'import sys; sys.exit(sys.version_info < (3, 10))' || {
  echo "Needs Python 3.10 or newer (Debian 12 / Ubuntu 22.04 or later)."; exit 1; }

REPO="$PWD"                   # the cam script runs from this folder, so git pull updates it
DIR="$HOME/keys-stream"       # Python tools live here
mkdir -p "$DIR"
python3 -m venv "$DIR/venv"
"$DIR/venv/bin/pip" install -U "yt-dlp[default]" deno

# Restarting daily also updates yt-dlp, which is the usual fix when YouTube changes something.
# Right after boot the update is skipped so the video comes back quickly.
cat > "$DIR/update.sh" <<'UPD'
#!/bin/sh
read -r up _ < /proc/uptime
[ "${up%.*}" -lt 900 ] && exit 0
exec "$(dirname "$0")/venv/bin/pip" install -q -U "yt-dlp[default]" deno
UPD
sudo tee /etc/systemd/system/keys-stream.service >/dev/null <<UNIT
[Unit]
Description=Florida Keys cam relay for the desk clock

[Service]
User=$(id -un)
WorkingDirectory=$DIR
Environment=PATH=$DIR/venv/bin:/usr/local/bin:/usr/bin:/bin
ExecStartPre=-/bin/sh $DIR/update.sh
ExecStart=$DIR/venv/bin/python -u $REPO/keys_stream.py$CAM_ARG
TimeoutStartSec=600
Restart=always
RestartSec=10
RuntimeMaxSec=1d

[Install]
WantedBy=multi-user.target
UNIT
sudo systemctl daemon-reload
sudo systemctl enable keys-stream
sudo systemctl restart keys-stream

echo "Waiting for video (up to 90 seconds)..."
for _ in $(seq 45); do
  if curl -fs -o /dev/null http://localhost:8090/frame.jpg; then
    echo "It works. Put this in config.h:"
    echo "  #define FRAME_URL    \"http://$(hostname -I | awk '{print $1}'):8090/frame.jpg\""
    exit 0
  fi
  sleep 2
done
echo "No video yet. The log says:"
sudo journalctl -u keys-stream -n 20 --no-pager
exit 1
