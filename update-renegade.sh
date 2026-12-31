#!/usr/bin/env bash
# Gets the latest version from git and restarts the cam. Keeps your chosen cam.
set -euo pipefail
cd "$(dirname "$0")"
git pull --ff-only
sudo systemctl restart --no-block keys-stream
echo "Updated. The video returns in a minute or two."
