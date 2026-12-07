#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Build the boot module and zip it laid out like an SD card, for a release.
#
#   tools/release.sh v0.1.0            build, test and write dist/s2dock-v0.1.0.zip
#   tools/release.sh v0.1.0 --draft    also create a draft GitHub release (gh CLI)
#
# The tag must exist, match s2dock.__version__, have a CHANGELOG.md section, and
# point at a clean HEAD. Needs Python, a C compiler, zip, and podman or docker.
set -euo pipefail
cd "$(dirname "$0")/.."
tag="${1:?usage: tools/release.sh <tag> [--draft]}"
if [ $# -gt 2 ] || { [ $# -eq 2 ] && [ "$2" != --draft ]; }; then
    echo "usage: tools/release.sh <tag> [--draft]" >&2
    exit 1
fi
py="${PYTHON:-python3}"

command -v zip >/dev/null 2>&1 || { echo "error: zip is required" >&2; exit 1; }
if [ "${2:-}" = --draft ]; then
    command -v gh >/dev/null 2>&1 || { echo "error: gh CLI is required for --draft" >&2; exit 1; }
fi

git rev-parse -q --verify "refs/tags/$tag" >/dev/null || { echo "tag $tag does not exist" >&2; exit 1; }
[ "$(git rev-parse "refs/tags/$tag^{commit}")" = "$(git rev-parse HEAD)" ] || { echo "HEAD is not at $tag" >&2; exit 1; }
[ -z "$(git status --porcelain --untracked-files=no)" ] || { echo "working tree has uncommitted changes" >&2; exit 1; }
ver="$("$py" -c 'import s2dock; print(s2dock.__version__)')"
[ "${tag#v}" = "$ver" ] || { echo "tag $tag does not match s2dock.__version__ ($ver)" >&2; exit 1; }

changelog_section="$("$py" - "$ver" <<'PY'
import re, sys
from pathlib import Path
ver = re.escape(sys.argv[1])
text = Path("CHANGELOG.md").read_text(encoding="utf-8")
m = re.search(rf"^## {ver}(?:\s|$)[^\n]*\n(.*?)(?=^## |\Z)", text, re.MULTILINE | re.DOTALL)
if not m or not m.group(1).strip():
    sys.exit(f"CHANGELOG.md has no section for {sys.argv[1]}")
print(m.group(1).strip())
PY
)"

tools/build-sysmodule.sh clean
tools/build-sysmodule.sh
"$py" -m unittest discover -s tests   # after the build, so the built module is checked too
"$py" tools/render-diagrams.py --check

rm -rf dist && mkdir dist
zip_name="s2dock-$tag.zip"
(cd runtime/sysmodule/out && zip -qrX "../../../dist/$zip_name" atmosphere)
"$py" -m zipfile -l "dist/$zip_name"

zip_sha="$("$py" -c 'import hashlib, sys; print(hashlib.sha256(open(sys.argv[1], "rb").read()).hexdigest())' "dist/$zip_name")"
printf '%s  %s\n' "$zip_sha" "$zip_name" > dist/SHA256SUMS.txt
printf '%s\n' "$changelog_section" > dist/notes.md

if [ "${2:-}" = --draft ]; then
    gh release create "$tag" "dist/$zip_name" dist/SHA256SUMS.txt --draft --verify-tag --title "$tag" --notes-file dist/notes.md
fi
