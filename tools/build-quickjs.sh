#!/bin/sh
# Idempotent QuickJS fetcher, ARM64/Clang WeakMap safety patcher, and builder.
# If vendor/quickjs/quickjs.c already exists, git clone / download is SKIPPED.
#
# Usage:
#   sh tools/build-quickjs.sh --fetch-only   # Fetch (if missing) & patch only
#   sh tools/build-quickjs.sh                # Fetch (if missing), patch & build ext/script.so
set -e

QJS_DIR="${QUICKJS_SRC:-vendor/quickjs}"
QJS_REPO="https://github.com/bellard/quickjs.git"
QJS_TARBALL="https://bellard.org/quickjs/quickjs-2025-04-26.tar.xz"
FETCH_ONLY=0

if [ "${1:-}" = "--fetch-only" ]; then
    FETCH_ONLY=1
fi

mkdir -p "$(dirname "$QJS_DIR")"

if [ -f "$QJS_DIR/quickjs.c" ]; then
    echo "[quickjs] Already present at $QJS_DIR — skipping git clone."
else
    echo "[quickjs] Fetching QuickJS source into $QJS_DIR ..."
    if command -v git >/dev/null 2>&1; then
        git clone --depth 1 "$QJS_REPO" "$QJS_DIR"
    elif command -v curl >/dev/null 2>&1; then
        curl -fL "$QJS_TARBALL" -o vendor/qjs.tar.xz
        mkdir -p "$QJS_DIR"
        tar -xJf vendor/qjs.tar.xz -C "$QJS_DIR" --strip-components=1
        rm -f vendor/qjs.tar.xz
    else
        echo "Error: install git or curl, or unpack QuickJS into $QJS_DIR" >&2
        exit 1
    fi
fi

# Idempotent WeakMap/WeakSet primitive-key safety patch (fixes ARM64/Clang js_map_has SIGSEGV)
if command -v python3 >/dev/null 2>&1; then
python3 - "$QJS_DIR/quickjs.c" <<'PYEOF'
import sys, re
p = sys.argv[1]
with open(p, "r", encoding="utf-8", errors="replace") as f:
    s = f.read()

if "SOIE_WEAKMAP_SAFE_PATCH" not in s:
    def patch_fn(src, fn_name, ret_val):
        pat = re.compile(
            r'(static\s+JSValue\s+' + fn_name + r'\s*\([^)]*\)\s*\{.*?if\s*\(\s*!s\s*\)\s*\n\s*return\s+JS_EXCEPTION;)',
            re.S
        )
        repl = (
            r'\1\n'
            r'    /* SOIE_WEAKMAP_SAFE_PATCH */\n'
            r'    if (s->is_weak && (argc <= 0 || (!JS_IsObject(argv[0]) && !JS_IsSymbol(argv[0]))))\n'
            r'        return ' + ret_val + r';'
        )
        return pat.sub(repl, src, count=1)

    s2 = patch_fn(s, "js_map_has", "JS_FALSE")
    s2 = patch_fn(s2, "js_map_get", "JS_UNDEFINED")
    s2 = patch_fn(s2, "js_map_delete", "JS_FALSE")
    s2 = re.sub(
        r'(static\s+JSMapRecord\s*\*\s*map_find_record\s*\([^)]*\)\s*\{)',
        r'\1\n    if (s->is_weak && !JS_IsObject(key) && !JS_IsSymbol(key))\n        return NULL;',
        s2, count=1
    )
    with open(p, "w", encoding="utf-8") as f:
        f.write(s2)
    print("[quickjs] Applied SOIE_WEAKMAP_SAFE_PATCH to", p)
else:
    print("[quickjs] SOIE_WEAKMAP_SAFE_PATCH already applied.")
PYEOF
else
    echo "[quickjs] Warning: python3 not found; skipping WeakMap safety patch."
fi

if [ "$FETCH_ONLY" = "1" ]; then
    exit 0
fi

echo "[quickjs] Building libsoie + ext/script.so from $QJS_DIR ..."
make QUICKJS_SRC="$QJS_DIR" lib/libsoie.so.0 ext/script.so
ls -lh ext/script.so
echo "[quickjs] Done! JavaScript (QuickJS) is enabled in ./browser/tgs"
