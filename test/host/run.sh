#!/usr/bin/env bash
# Host tests for the code that needs no Arduino (no PlatformIO, no device): ./test/host/run.sh
set -euo pipefail
cd "$(dirname "$0")/../.."
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT
for t in test/host/*_test.cpp; do
  name="$(basename "$t" .cpp)"
  src="src/${name%_test}.cpp"
  c++ -std=c++17 -Wall -Wextra -Werror -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -o "$out/$name" "$t" "$src"
  echo "$name:"
  "$out/$name"
done
