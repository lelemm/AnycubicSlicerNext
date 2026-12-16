#!/bin/bash
# Renders every scene in en/pt × light/dark × 1600x900/1280x720 into $1 (default mock/shots).
# Needs the mock running on 8770: python3 mock/mock_server.py ../../resources/web/workbench 8770
cd "$(dirname "$0")/.."
OUT=${1:-mock/shots}
IFS=, read -ra SZ <<< "${SIZES:-1600 900,1280 720}"
for size in "${SZ[@]}"; do
  for lang in en pt_BR; do
    for dark in 0 1; do
      LANG_UI=$lang DARK=$dark node mock/drive.mjs mock/scenes/all.mjs $size "$OUT" | grep -v '^shot' || true
    done
  done
done
