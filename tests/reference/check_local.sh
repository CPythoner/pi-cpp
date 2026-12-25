#!/usr/bin/env bash
# Run the pinned pi comparisons on a local POSIX host with Ninja and Node.
set -euo pipefail

if [[ $# != 1 || ! -f "$1/packages/ai/package.json" || ! -x "$1/node_modules/.bin/tsx" ]]; then
    echo "Usage: $0 PATH_TO_PI_CHECKOUT (install pi dependencies first)" >&2
    exit 2
fi
pi_root=$(cd -- "$1" && pwd -P)
cd -- "$(dirname -- "$0")/../.."
export PYTHONDONTWRITEBYTECODE=1
jobs=${CMAKE_BUILD_PARALLEL_LEVEL:-3}
fixtures=tests/fixtures/pi-v0.80.0

cmake --preset release
cmake --build --preset release --parallel "$jobs" --target picpp pi_reference_trace pi_agent_reference_trace
python3 tests/reference/run_differential.py --pi-root "$pi_root" \
    --cpp-runner build/release/tests/pi_reference_trace \
    --output-dir build/reference-traces --fixture-dir "$fixtures/traces"
python3 tests/reference/test_agent_differential.py
python3 tests/reference/run_agent_differential.py --pi-root "$pi_root" \
    --cpp-runner build/release/tests/pi_agent_reference_trace \
    --output-dir build/agent-reference-traces --fixture-dir "$fixtures/agent-traces"

cmake -S tests/reference -B build/sdk-consumers -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/sdk-consumers --parallel "$jobs"
for tool in read mutation bash prompt config session; do
    python3 "tests/reference/run_${tool}_differential.py" \
        --pi-root "$pi_root" --cpp-runner "build/sdk-consumers/${tool}_consumer"
done
python3 tests/reference/run_catalog_differential.py --pi-root "$pi_root" --cpp-runner build/sdk-consumers/config_consumer
python3 tests/reference/run_print_differential.py --pi-root "$pi_root" --cpp-runner build/release/picpp

cmake --build --preset release --parallel "$jobs" --target anthropic_consumer compat_consumer
python3 tests/reference/test_compat_http.py build/release/tests/compat_consumer "$pi_root"
python3 tests/reference/test_anthropic_http.py --pi-root "$pi_root" \
    --cpp-runner build/release/tests/anthropic_consumer --cli build/release/picpp
python3 tests/reference/test_model_switch.py build/release/picpp build/sdk-consumers/config_consumer "$pi_root"
