#!/bin/sh
# Optional helper: clones upstream Soie (SliTazOS) at pinned tag 0.2.1 into
# vendor/soie-upstream for reference/diffing.
# Note: tgs already bundles the full patched Soie 0.2.1 engine inside lib/ and shell/.
# If vendor/soie-upstream/.git already exists, git clone is SKIPPED.
set -e

UP_DIR="vendor/soie-upstream"
UP_REPO="https://github.com/slitazos/soie.git"
UP_TAG="0.2.1"

mkdir -p vendor

if [ -d "$UP_DIR/.git" ] || [ -f "$UP_DIR/Makefile" ]; then
    echo "[soie-upstream] Already present at $UP_DIR — skipping git clone."
    exit 0
fi

if ! command -v git >/dev/null 2>&1; then
    echo "Error: git is required to fetch upstream Soie reference." >&2
    exit 1
fi

echo "[soie-upstream] Cloning $UP_REPO (tag $UP_TAG) into $UP_DIR ..."
if ! git clone --depth 1 --branch "$UP_TAG" "$UP_REPO" "$UP_DIR" 2>/dev/null; then
    git clone --depth 1 "$UP_REPO" "$UP_DIR"
fi
echo "[soie-upstream] Ready at $UP_DIR"
