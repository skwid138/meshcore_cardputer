#!/usr/bin/env bash
# Integration tests of the combined review tree (Session 16, lane D1): ./test/integration/run.sh
# The modules together, with the real store.cpp on a fake SPIFFS (shim/). Same flags as test/host/run.sh.
# Exit 0: all checks pass; 2: only checks marked RED (documented defects) fail; 1: another check fails.
set -uo pipefail
cd "$(dirname "$0")/../.."
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT
c++ -std=c++17 -Wall -Wextra -Werror -O1 -fsanitize=address,undefined -fno-sanitize-recover=all \
  -I test/integration/shim -D LORA_FREQ=910.525 -D LORA_BW=62.5 -D LORA_SF=7 -D LORA_CR=5 -D LORA_TX_POWER=22 \
  -D MAX_GROUP_CHANNELS=8 -o "$out/combined_test" test/integration/combined_test.cpp \
  src/msg_record.cpp src/file_swap.cpp src/lazy_save.cpp src/sent_msgs.cpp src/reboot_save.cpp || exit 1
echo "combined_test:"
"$out/combined_test"
