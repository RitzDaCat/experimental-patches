#!/usr/bin/env bash

set -euo pipefail

project_root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
mkdir -p "$project_root/artifacts/build/tools"
"${CXX:-c++}" -O3 -std=c++20 -DNDEBUG \
    "$project_root/bench/observer_cost.cpp" \
    -o "$project_root/artifacts/build/tools/observer_cost_bench"
exec "$project_root/artifacts/build/tools/observer_cost_bench" "$@"
