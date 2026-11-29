#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Build the runtime system module (runtime/sysmodule) in the devkitpro/devkita64
# container, and verify that every SVC in the built NSO is allowed in s2dock.json.
#
#   tools/build-sysmodule.sh          build and check SVCs
#   tools/build-sysmodule.sh clean    remove build products
#
# Result: runtime/sysmodule/out/atmosphere/contents/4200005332444F43/
set -euo pipefail
cd "$(dirname "$0")/.."
if [ -n "${CONTAINER:-}" ]; then
    engine="$CONTAINER"
elif command -v podman >/dev/null 2>&1; then
    engine=podman
elif command -v docker >/dev/null 2>&1; then
    engine=docker
else
    echo "error: podman or docker is required to build the sysmodule" >&2
    exit 1
fi
image="${DEVKITA64_IMAGE:-docker.io/devkitpro/devkita64:20260219}"
opts=()
case "$(basename "$engine")" in
    podman) opts+=(--security-opt label=disable) ;;
    docker) opts+=(--user "$(id -u):$(id -g)") ;;
esac
"$engine" run --rm ${opts[@]+"${opts[@]}"} \
    -v "$PWD:/src" -w /src/runtime/sysmodule \
    "$image" make "$@"

# The SVCs in the built module must all be allowed in s2dock.json.
[ "${1:-}" = clean ] || "${PYTHON:-python3}" -m unittest discover -s tests -p test_s2dock.py -k SysmoduleArtifactTest
