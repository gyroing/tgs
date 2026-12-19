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

# Idempotent Atomics external notify bridge patch (for Wasm memory.atomic.wait/notify)
qh = p[:-2] + ".h"
with open(qh, "r", encoding="utf-8", errors="replace") as f:
    hs = f.read()
if "JS_AtomicsNotifyPtr" not in hs:
    decl = (
        "\ntypedef uint32_t JS_AtomicsExternalNotify(void *ptr, uint32_t count);\n"
        "void JS_AtomicsSetNotifyHook(JS_AtomicsExternalNotify *cb);\n"
        "uint32_t JS_AtomicsNotifyPtr(void *ptr, uint32_t count);"
    )
    patched_h = False
    for target_h in (
        "void JS_AtomicsSetAsyncWaker(JS_AtomicsAsyncWaker *cb, void *opaque);",
        "const JSSharedArrayBufferFunctions *sf);",
    ):
        if target_h in hs:
            hs = hs.replace(target_h, target_h + decl, 1)
            patched_h = True
            break
    if not patched_h:
        sys.stderr.write("[quickjs] ERROR: could not locate Atomics header anchor in " + qh + "\n")
        sys.exit(1)
    with open(qh, "w", encoding="utf-8") as f:
        f.write(hs)
    print("[quickjs] Applied SOIE_ATOMICS_BRIDGE_PATCH to", qh)

with open(p, "r", encoding="utf-8", errors="replace") as f:
    cs = f.read()
if "SOIE_ATOMICS_BRIDGE_PATCH" not in cs:
    if "static void *js_atomics_async_waker_opaque;" in cs:
        cs = cs.replace(
            "static void *js_atomics_async_waker_opaque;",
            "static void *js_atomics_async_waker_opaque;\nstatic JS_AtomicsExternalNotify *js_atomics_ext_notify_cb;",
            1,
        )
        waker_fn = (
            "void JS_AtomicsSetAsyncWaker(JS_AtomicsAsyncWaker *cb, void *opaque)\n"
            "{\n"
            "    pthread_mutex_lock(&js_atomics_mutex);\n"
            "    js_atomics_async_waker_cb = cb;\n"
            "    js_atomics_async_waker_opaque = opaque;\n"
            "    pthread_mutex_unlock(&js_atomics_mutex);\n"
            "}"
        )
        bridge_fn = (
            waker_fn + "\n\n"
            "/* SOIE_ATOMICS_BRIDGE_PATCH: bidirectional Atomics.notify bridge for Wasm */\n"
            "void JS_AtomicsSetNotifyHook(JS_AtomicsExternalNotify *cb)\n"
            "{\n"
            "    pthread_mutex_lock(&js_atomics_mutex);\n"
            "    js_atomics_ext_notify_cb = cb;\n"
            "    pthread_mutex_unlock(&js_atomics_mutex);\n"
            "}\n\n"
            "uint32_t JS_AtomicsNotifyPtr(void *ptr, uint32_t count)\n"
            "{\n"
            "    struct list_head *el, *el1, waiter_list;\n"
            "    JSAtomicsWaiter *waiter;\n"
            "    uint32_t n = 0;\n"
            "    if (!ptr || count == 0) return 0;\n"
            "    init_list_head(&waiter_list);\n"
            "    pthread_mutex_lock(&js_atomics_mutex);\n"
            "    list_for_each_safe(el, el1, &js_atomics_waiter_list) {\n"
            "        waiter = list_entry(el, JSAtomicsWaiter, link);\n"
            "        if (waiter->ptr == ptr) {\n"
            "            if (waiter->is_async) {\n"
            "                if (waiter->async_state != 0) continue;\n"
            "                waiter->async_state = 1;\n"
            "                if (js_atomics_async_waker_cb)\n"
            "                    js_atomics_async_waker_cb(waiter->owner_rt, js_atomics_async_waker_opaque);\n"
            "                n++;\n"
            "            } else {\n"
            "                list_del(&waiter->link);\n"
            "                waiter->linked = FALSE;\n"
            "                list_add_tail(&waiter->link, &waiter_list);\n"
            "                n++;\n"
            "            }\n"
            "            if (n >= count) break;\n"
            "        }\n"
            "    }\n"
            "    list_for_each(el, &waiter_list) {\n"
            "        waiter = list_entry(el, JSAtomicsWaiter, link);\n"
            "        pthread_cond_signal(&waiter->cond);\n"
            "    }\n"
            "    pthread_mutex_unlock(&js_atomics_mutex);\n"
            "    return n;\n"
            "}"
        )
        cs = cs.replace(waker_fn, bridge_fn, 1)
        notify_end = (
            "        /* better to resolve the promise outside the mutex */\n"
            "        if (!list_empty(&async_waiter_list))\n"
            "            notify_async_waiters(ctx, &async_waiter_list);\n"
            "    }\n"
            "    return JS_NewInt32(ctx, n);"
        )
        notify_end_new = (
            "        /* better to resolve the promise outside the mutex */\n"
            "        if (!list_empty(&async_waiter_list))\n"
            "            notify_async_waiters(ctx, &async_waiter_list);\n\n"
            "        if (js_atomics_ext_notify_cb && n < count) {\n"
            "            n += (int32_t)js_atomics_ext_notify_cb(ptr, (uint32_t)(count - n));\n"
            "        }\n"
            "    }\n"
            "    return JS_NewInt32(ctx, n);"
        )
        cs = cs.replace(notify_end, notify_end_new, 1)
    else:
        # Older QuickJS without Atomics.waitAsync / JS_AtomicsSetAsyncWaker
        cs = cs.replace(
            "static pthread_mutex_t js_atomics_mutex = PTHREAD_MUTEX_INITIALIZER;",
            "static pthread_mutex_t js_atomics_mutex = PTHREAD_MUTEX_INITIALIZER;\n"
            "static JS_AtomicsExternalNotify *js_atomics_ext_notify_cb;",
            1,
        )
        old_anchor = "static JSValue js_atomics_notify("
        old_bridge = (
            "/* SOIE_ATOMICS_BRIDGE_PATCH: bidirectional Atomics.notify bridge for Wasm */\n"
            "void JS_AtomicsSetNotifyHook(JS_AtomicsExternalNotify *cb)\n"
            "{\n"
            "    pthread_mutex_lock(&js_atomics_mutex);\n"
            "    js_atomics_ext_notify_cb = cb;\n"
            "    pthread_mutex_unlock(&js_atomics_mutex);\n"
            "}\n\n"
            "uint32_t JS_AtomicsNotifyPtr(void *ptr, uint32_t count)\n"
            "{\n"
            "    struct list_head *el, *el1, waiter_list;\n"
            "    JSAtomicsWaiter *waiter;\n"
            "    uint32_t n = 0;\n"
            "    if (!ptr || count == 0) return 0;\n"
            "    init_list_head(&waiter_list);\n"
            "    pthread_mutex_lock(&js_atomics_mutex);\n"
            "    list_for_each_safe(el, el1, &js_atomics_waiter_list) {\n"
            "        waiter = list_entry(el, JSAtomicsWaiter, link);\n"
            "        if (waiter->ptr == ptr) {\n"
            "            list_del(&waiter->link);\n"
            "            waiter->linked = FALSE;\n"
            "            list_add_tail(&waiter->link, &waiter_list);\n"
            "            n++;\n"
            "            if (n >= count) break;\n"
            "        }\n"
            "    }\n"
            "    list_for_each(el, &waiter_list) {\n"
            "        waiter = list_entry(el, JSAtomicsWaiter, link);\n"
            "        pthread_cond_signal(&waiter->cond);\n"
            "    }\n"
            "    pthread_mutex_unlock(&js_atomics_mutex);\n"
            "    return n;\n"
            "}\n\n"
        )
        cs = cs.replace(old_anchor, old_bridge + old_anchor, 1)
        old_end = (
            "        pthread_mutex_unlock(&js_atomics_mutex);\n"
            "    }\n"
            "    return JS_NewInt32(ctx, n);"
        )
        old_end_new = (
            "        pthread_mutex_unlock(&js_atomics_mutex);\n"
            "        if (js_atomics_ext_notify_cb && n < count) {\n"
            "            n += (int32_t)js_atomics_ext_notify_cb(ptr, (uint32_t)(count - n));\n"
            "        }\n"
            "    }\n"
            "    return JS_NewInt32(ctx, n);"
        )
        cs = cs.replace(old_end, old_end_new, 1)
    if "SOIE_ATOMICS_BRIDGE_PATCH" not in cs:
        sys.stderr.write("[quickjs] ERROR: failed to apply SOIE_ATOMICS_BRIDGE_PATCH to " + p + "\n")
        sys.exit(1)
    with open(p, "w", encoding="utf-8") as f:
        f.write(cs)
    print("[quickjs] Applied SOIE_ATOMICS_BRIDGE_PATCH to", p)
else:
    print("[quickjs] SOIE_ATOMICS_BRIDGE_PATCH already applied.")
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
