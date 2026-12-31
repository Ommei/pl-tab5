#!/bin/sh
# PC上でデータ読み取りのテストを実行する（Git Bashで実行）。
# 初回のみ: uv venv .venv && uv pip install --python .venv ziglang
cd "$(dirname "$0")" && mkdir -p build &&
.venv/Scripts/python -m ziglang c++ -std=c++17 -O1 -g -Wall -Wextra \
  -I ../lib/pldata -I ../.pio/libdeps/tab5/ArduinoJson/src \
  test_parse.cpp ../lib/pldata/pl_parse.cpp -o build/test_parse.exe &&
./build/test_parse.exe fixtures
