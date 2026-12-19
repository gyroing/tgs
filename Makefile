# TGS (Text Graphic Soie) — Pure Terminal Web Browser built on Soie 0.2.1 + liboctant
# Zero X11, Wayland, GTK, Qt, or SDL dependencies.
#
# Supported platforms:
#   - Termux (Android ARM64 / ARMv7)
#   - Linux (Debian, Ubuntu, Fedora, Arch, Alpine/musl)
#   - Windows Subsystem for Linux (WSL / WSL2)
#   - macOS (Apple Silicon & Intel via Homebrew)
#   - FreeBSD / BSD
#
# Quick start:
#   make                          # Auto-detects platform, fetches/patches QuickJS if missing, builds everything
#   make NO_JS=1                  # Offline build without JavaScript
#   make AUDIO=pulse|alsa|none    # Override audio backend
#   make NO_TTF=0|1               # Force Octant-TTF (0) or Native-only (1)
#   make check                    # Run unit, liboctant, and terminal render tests
#   make package                  # Create portable tarball in dist/
#   make info                     # Print detected platform & build configuration
#   make help                     # Show all targets and variables

VERSION = 0.2.1
SOVERSION = 0
UNAME_S := $(shell uname -s)
UNAME_M := $(shell uname -m)
IS_TERMUX := $(if $(wildcard /data/data/com.termux/files/usr),1,0)
IS_WSL := $(if $(or $(WSL_DISTRO_NAME),$(wildcard /proc/sys/fs/binfmt_misc/WSLInterop)),1,0)

# Platform-aware PREFIX, shared-library flags, RPATH, and libdl
ifeq ($(UNAME_S),Darwin)
  PREFIX ?= $(if $(wildcard /opt/homebrew/bin/brew),/opt/homebrew,/usr/local)
  SONAME_FLAG = -Wl,-install_name,@rpath/libsoie.so.$(SOVERSION)
  override CPPFLAGS += -D_DARWIN_C_SOURCE
  RPATH = -Wl,-rpath,@loader_path/../lib
  DL_LIB =
  SCRIPT_OS_CFLAGS =
else ifneq ($(filter FreeBSD OpenBSD NetBSD DragonFly,$(UNAME_S)),)
  PREFIX ?= /usr/local
  SONAME_FLAG = -Wl,-soname,libsoie.so.$(SOVERSION)
  RPATH = -Wl,-rpath,'$$ORIGIN/../lib'
  DL_LIB =
  SCRIPT_OS_CFLAGS =
else
  ifeq ($(IS_TERMUX),1)
    PREFIX ?= /data/data/com.termux/files/usr
  else
    PREFIX ?= /usr
  endif
  SONAME_FLAG = -Wl,-soname,libsoie.so.$(SOVERSION)
  RPATH = -Wl,-rpath,'$$ORIGIN/../lib'
  DL_LIB = -ldl
  SCRIPT_OS_CFLAGS = -D_GNU_SOURCE
endif

DESTDIR ?=
CC ?= cc
AR ?= ar
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -g
override CFLAGS += -std=c99 -Wall -Wextra -pedantic -fPIC
override CPPFLAGS += -Ilib -Iliboctant/include

# Set NO_JS=1 to skip QuickJS fetch/build (e.g. completely offline builds)
NO_JS ?= 0
# Set NO_WASM=1 to skip WAMR WebAssembly runtime fetch/build
NO_WASM ?= 0

HARFBUZZ ?= $(shell $(PKG_CONFIG) --exists harfbuzz && echo 1 || echo 0)
FONT_PKGS = freetype2
ifeq ($(HARFBUZZ),1)
FONT_PKGS += harfbuzz
override CPPFLAGS += -DSOIE_HARFBUZZ
endif
override CPPFLAGS += $(shell $(PKG_CONFIG) --cflags $(FONT_PKGS))

# libjpeg (use pkg-config on Homebrew/BSD/modern distros, fall back to -ljpeg)
ifeq ($(shell $(PKG_CONFIG) --exists libjpeg && echo y),y)
JPEG_CFLAGS = $(shell $(PKG_CONFIG) --cflags libjpeg)
JPEG_LIBS   = $(shell $(PKG_CONFIG) --libs libjpeg)
else
JPEG_CFLAGS =
JPEG_LIBS   = -ljpeg
endif

# liboctant merged Octant-TTF mode: auto-enabled when freetype2 + harfbuzz + fribidi exist.
NO_TTF ?= $(shell $(PKG_CONFIG) --exists freetype2 harfbuzz fribidi && echo 0 || echo 1)
ifeq ($(NO_TTF),1)
OCTANT_CPPFLAGS = -Iliboctant/include -DOCTANT_NO_TTF
OCTANT_LIBS = -lm
else
OCTANT_CPPFLAGS = -Iliboctant/include $(shell $(PKG_CONFIG) --cflags freetype2 harfbuzz fribidi)
OCTANT_LIBS = $(shell $(PKG_CONFIG) --libs freetype2 harfbuzz fribidi) -lm
endif

HAS_GNUTLS := $(shell $(PKG_CONFIG) --exists gnutls && echo 1 || echo 0)
SHELL_PKGS = zlib libpng
ifeq ($(HAS_GNUTLS),1)
SHELL_PKGS += gnutls
else
SHELL_EXTRA_CPPFLAGS = -DSOIE_NO_TLS
endif

HAS_BROTLI := $(shell $(PKG_CONFIG) --exists libbrotlidec && echo 1 || echo 0)
ifeq ($(HAS_BROTLI),1)
BROTLI_CFLAGS = $(shell $(PKG_CONFIG) --cflags libbrotlidec)
BROTLI_LIBS   = $(shell $(PKG_CONFIG) --libs libbrotlidec)
BROTLI        = -DSOIE_BROTLI $(BROTLI_CFLAGS)
else
BROTLI_LIBS =
BROTLI      =
endif

HAS_ZSTD := $(shell $(PKG_CONFIG) --exists libzstd && echo 1 || echo 0)
ifeq ($(HAS_ZSTD),1)
ZSTD_CFLAGS = $(shell $(PKG_CONFIG) --cflags libzstd)
ZSTD_LIBS   = $(shell $(PKG_CONFIG) --libs libzstd)
ZSTD        = -DSOIE_ZSTD $(ZSTD_CFLAGS)
else
ZSTD_LIBS =
ZSTD      =
endif

LIB_OBJS = lib/dom.o lib/dump.o lib/encoding.o lib/tokenizer.o \
	lib/treebuilder.o lib/csssyntax.o lib/selector.o lib/values.o \
	lib/props.o lib/media.o lib/cascade.o lib/url.o lib/ua-css.o \
	lib/text.o lib/boxes.o lib/block.o lib/inline.o lib/table.o lib/font.o lib/paint.o \
	lib/image.o lib/svg.o lib/forms.o lib/flex.o lib/grid.o lib/ext.o \
	lib/query.o lib/script.o lib/player.o lib/damage.o lib/csp.o \
	lib/xml.o lib/canvas.o

LIBS = $(shell $(PKG_CONFIG) --libs $(FONT_PKGS) libpng) $(JPEG_LIBS) -lm $(DL_LIB)
override CPPFLAGS += $(shell $(PKG_CONFIG) --cflags libpng) $(JPEG_CFLAGS)

HEADERS = lib/soie/soie.h lib/soie/dom.h lib/soie/html.h lib/soie/style.h \
	lib/soie/layout.h lib/soie/canvas.h lib/soie/ext.h
INTERNAL = lib/internal.h lib/parser.h lib/tags.h lib/css.h lib/props.h \
	lib/layout.h lib/font.h lib/paint.h lib/image.h
EXTDIR = $(PREFIX)/lib/soie/ext

OCTANT_OBJS = liboctant/src/octant_common.o liboctant/src/octant_img.o \
	liboctant/src/octant_text.o liboctant/src/octant_edit.o
OCTANT_HEADERS = liboctant/include/octant_common.h liboctant/include/octant_img.h \
	liboctant/include/octant_text.h liboctant/include/octant_edit.h

SHELL_OBJS = shell/shell.o shell/net.o shell/proxy.o shell/h2.o shell/ws.o shell/fetch.o shell/debug.o \
	shell/settings.o shell/auth.o shell/pass.o shell/cache.o
SHELL_HEADERS = shell/shell.h shell/net.h shell/proxy.h shell/h2.h shell/ws.h shell/fetch.h shell/debug.h \
	shell/settings.h shell/auth.h shell/pass.h shell/cache.h

# Extensions
EXTS = ext/cookies.so ext/block.so
HAS_WEBP := $(shell $(PKG_CONFIG) --exists libwebp && echo 1 || echo 0)
ifeq ($(HAS_WEBP),1)
EXTS += ext/webp.so
endif

HAS_PULSE := $(shell $(PKG_CONFIG) --exists libpulse-simple && echo 1 || echo 0)
HAS_ALSA  := $(shell $(PKG_CONFIG) --exists alsa && echo 1 || echo 0)
ifeq ($(AUDIO),)
  ifeq ($(HAS_PULSE),1)
    AUDIO = pulse
  else ifeq ($(HAS_ALSA),1)
    AUDIO = alsa
  else
    AUDIO = none
  endif
endif
ifeq ($(AUDIO),pulse)
  AUDIO_CFLAGS = -DSOIE_AUDIO_PULSE $(shell $(PKG_CONFIG) --cflags libpulse-simple)
  AUDIO_LIBS   = $(shell $(PKG_CONFIG) --libs libpulse-simple)
else ifeq ($(AUDIO),alsa)
  AUDIO_CFLAGS = -DSOIE_AUDIO_ALSA $(shell $(PKG_CONFIG) --cflags alsa)
  AUDIO_LIBS   = $(shell $(PKG_CONFIG) --libs alsa)
else
  AUDIO_CFLAGS = -DSOIE_AUDIO_NONE
  AUDIO_LIBS   =
endif

FFMPEG_PKGS = libavformat libavcodec libswscale libswresample libavutil
HAS_FFMPEG := $(shell $(PKG_CONFIG) --exists $(FFMPEG_PKGS) && echo 1 || echo 0)
ifeq ($(HAS_FFMPEG),1)
EXTS += ext/media.so
endif

# JavaScript (QuickJS): auto-fetched & patched if missing; never re-cloned if already present.
QUICKJS_SRC ?= $(if $(wildcard vendor/quickjs/quickjs.c),vendor/quickjs,)
QUICKJS ?= $(PREFIX)
ifneq ($(QUICKJS_SRC),)
QJS_INC = $(QUICKJS_SRC)
QJS_SRCS_OPT = $(wildcard $(QUICKJS_SRC)/dtoa.c)
QJS_OBJS = ext/script/qjs-quickjs.o ext/script/qjs-libregexp.o \
	ext/script/qjs-libunicode.o ext/script/qjs-cutils.o \
	$(if $(QJS_SRCS_OPT),ext/script/qjs-dtoa.o,)
else ifneq ($(wildcard $(QUICKJS)/lib/quickjs/libquickjs.a),)
QJS_INC = $(QUICKJS)/include/quickjs
QJS_OBJS = $(QUICKJS)/lib/quickjs/libquickjs.a
else ifneq ($(wildcard $(QUICKJS)/lib/libquickjs.a),)
QJS_INC = $(if $(wildcard $(QUICKJS)/include/quickjs/quickjs.h),$(QUICKJS)/include/quickjs,$(QUICKJS)/include)
QJS_OBJS = $(QUICKJS)/lib/libquickjs.a
else ifneq ($(wildcard $(QUICKJS)/lib/libquickjs.so),)
QJS_INC = $(if $(wildcard $(QUICKJS)/include/quickjs/quickjs.h),$(QUICKJS)/include/quickjs,$(QUICKJS)/include)
QJS_OBJS = -L$(QUICKJS)/lib -lquickjs
endif

# WebAssembly (WAMR): auto-fetched & built statically once if missing; never re-cloned.
WAMR_DIR ?= vendor/wamr
WAMR_LIB ?= $(if $(wildcard $(WAMR_DIR)/build/libvmlib.a),$(WAMR_DIR)/build/libvmlib.a,)
ifneq ($(NO_WASM),1)
ifneq ($(WAMR_LIB),)
WAMR_INC = $(WAMR_DIR)/core/iwasm/include
WAMR_CPPFLAGS = -DSOIE_WASM -isystem $(WAMR_INC)
WAMR_EXTRA_LIBS := $(strip \
	$(shell echo 'int main(void){return 0;}' | $(CC) -x c - -llog -o /dev/null 2>/dev/null && echo -llog) \
	$(shell echo 'int main(void){return 0;}' | $(CC) -x c - -landroid-posix-semaphore -o /dev/null 2>/dev/null && echo -landroid-posix-semaphore))
WAMR_LINK = $(WAMR_LIB) $(WAMR_EXTRA_LIBS)
endif
endif

CORE_TARGETS = liboctant/liboctant.a lib/libsoie.a lib/libsoie.so.$(SOVERSION) \
	browser/tgs tools/tgs-render tools/soie-render $(EXTS) soie.pc soie-uninstalled.pc

all: $(CORE_TARGETS) js-auto

js-auto: lib/libsoie.so.$(SOVERSION)
ifeq ($(NO_JS),1)
	@echo "[build] NO_JS=1 -- skipping ext/script.so"
else
	@if [ "$(NO_WASM)" != "1" ] && { [ ! -f "$(WAMR_DIR)/build/libvmlib.a" ] || \
	    ! grep -q "soie_wamr_atomic_notify_addr" "$(WAMR_DIR)/core/iwasm/include/wasm_c_api.h" 2>/dev/null || \
	    ! grep -q "soie_wamr_atomic_notify_addr" "$(WAMR_DIR)/core/iwasm/common/wasm_shared_memory.c" 2>/dev/null || \
	    [ patches/wamr-tgs.patch -nt "$(WAMR_DIR)/build/libvmlib.a" ]; }; then \
		sh tools/build-wamr.sh; \
	fi
ifneq ($(QJS_OBJS),)
	@if [ -f "$(QUICKJS_SRC)/quickjs.h" ] && \
	    { ! grep -q "JS_AtomicsNotifyPtr" "$(QUICKJS_SRC)/quickjs.h" 2>/dev/null || \
	      ! grep -q "SOIE_ATOMICS_BRIDGE_PATCH" "$(QUICKJS_SRC)/quickjs.c" 2>/dev/null; }; then \
		QUICKJS_SRC="$(QUICKJS_SRC)" sh tools/build-quickjs.sh --fetch-only; \
	fi
	@$(MAKE) --no-print-directory QUICKJS_SRC="$(QUICKJS_SRC)" QUICKJS="$(QUICKJS)" NO_WASM="$(NO_WASM)" AUDIO="$(AUDIO)" ext/script.so
else
	@sh tools/build-quickjs.sh --fetch-only
	@$(MAKE) --no-print-directory QUICKJS_SRC="vendor/quickjs" NO_WASM="$(NO_WASM)" AUDIO="$(AUDIO)" ext/script.so
endif
endif

liboctant/src/%.o: liboctant/src/%.c $(OCTANT_HEADERS)
	$(CC) -std=c99 -O2 -Wall -Wextra -fPIC $(OCTANT_CPPFLAGS) -c -o $@ $<

liboctant/liboctant.a: $(OCTANT_OBJS)
	rm -f $@
	$(AR) rcs $@ $(OCTANT_OBJS)

lib/libsoie.a: $(LIB_OBJS)
	rm -f $@
	$(AR) rcs $@ $(LIB_OBJS)

lib/libsoie.so.$(SOVERSION): $(LIB_OBJS)
	$(CC) -shared $(SONAME_FLAG) $(LDFLAGS) \
		-o $@ $(LIB_OBJS) $(LIBS)

$(LIB_OBJS): $(HEADERS) $(INTERNAL)

FAST_CFLAGS = -O2 -fno-math-errno
lib/paint.o lib/image.o lib/svg.o: override CFLAGS += $(FAST_CFLAGS)
lib/tokenizer.o: lib/entities.inc

lib/ua-css.c: lib/ua.css
	{ echo 'const char *const ua_css[] = {'; \
	  sed 's/\\/\\\\/g; s/"/\\"/g; s/^/"/; s/$$/\\n",/' lib/ua.css; \
	  echo '0 };'; } > $@

$(SHELL_OBJS): $(SHELL_HEADERS) $(HEADERS)
$(SHELL_OBJS): override CPPFLAGS += $(shell $(PKG_CONFIG) --cflags $(SHELL_PKGS)) \
	$(SHELL_EXTRA_CPPFLAGS) -DSOIE_EXT_DIR='"$(EXTDIR)"' $(BROTLI) $(ZSTD)

browser/term_render.o: browser/term_render.c browser/term_render.h $(OCTANT_HEADERS) $(HEADERS)
	$(CC) -std=c99 -O2 -Wall -Wextra -fPIC -Ilib $(OCTANT_CPPFLAGS) -c -o $@ $<

browser/file_browser.o: browser/file_browser.c browser/file_browser.h $(OCTANT_HEADERS)
	$(CC) -std=c99 -O2 -Wall -Wextra -fPIC $(OCTANT_CPPFLAGS) -c -o $@ $<

browser/tgs.o: browser/tgs.c browser/term_render.h browser/file_browser.h $(OCTANT_HEADERS) $(SHELL_HEADERS) $(HEADERS)
	$(CC) -std=c99 -O2 -Wall -Wextra -fPIC -Ilib -Ishell $(OCTANT_CPPFLAGS) -c -o $@ $<

browser/tgs: browser/tgs.o browser/term_render.o browser/file_browser.o $(SHELL_OBJS) \
	lib/libsoie.so.$(SOVERSION) liboctant/liboctant.a
	$(CC) $(LDFLAGS) $(RPATH) -o $@ browser/tgs.o browser/term_render.o browser/file_browser.o $(SHELL_OBJS) \
		lib/libsoie.so.$(SOVERSION) liboctant/liboctant.a \
		$(LIBS) $(OCTANT_LIBS) $(shell $(PKG_CONFIG) --libs $(SHELL_PKGS)) $(BROTLI_LIBS) $(ZSTD_LIBS) -lpthread

tools/tgs-render.o: tools/tgs-render.c browser/term_render.h $(OCTANT_HEADERS) $(HEADERS)
	$(CC) -std=c99 -O2 -Wall -Wextra -fPIC -Ilib -Ibrowser $(OCTANT_CPPFLAGS) -c -o $@ $<

tools/tgs-render: tools/tgs-render.o browser/term_render.o \
	lib/libsoie.a liboctant/liboctant.a
	$(CC) $(LDFLAGS) -o $@ tools/tgs-render.o browser/term_render.o \
		lib/libsoie.a liboctant/liboctant.a $(LIBS) $(OCTANT_LIBS)

tools/soie-render.o: override CPPFLAGS += -DSOIE_EXT_DIR='"$(EXTDIR)"'
tools/soie-render: tools/soie-render.o lib/libsoie.so.$(SOVERSION)
	$(CC) $(LDFLAGS) $(RPATH) -o $@ tools/soie-render.o \
		lib/libsoie.so.$(SOVERSION) $(LIBS)

ext/%.so: ext/%.c lib/libsoie.so.$(SOVERSION) $(HEADERS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -shared $(LDFLAGS) $(RPATH) -o $@ $< \
		lib/libsoie.so.$(SOVERSION) $(EXT_LIBS)

ext/cookies.so: EXT_LIBS = -lpthread
ext/media.so: override CPPFLAGS += $(shell $(PKG_CONFIG) --cflags $(FFMPEG_PKGS)) $(AUDIO_CFLAGS)
ext/media.so: EXT_LIBS = $(shell $(PKG_CONFIG) --libs $(FFMPEG_PKGS)) $(AUDIO_LIBS) -lpthread -lm
WEBP_INCDIR := $(shell $(PKG_CONFIG) --variable=includedir libwebp 2>/dev/null)
ext/webp.so: override CPPFLAGS += $(shell $(PKG_CONFIG) --cflags libwebp) $(if $(wildcard $(WEBP_INCDIR)/webp/decode.h),-I$(WEBP_INCDIR)/webp,$(if $(wildcard /usr/include/webp/decode.h),-I/usr/include/webp,))
ext/webp.so: EXT_LIBS = $(shell $(PKG_CONFIG) --libs libwebp)

# --- JavaScript Extension (QuickJS -> ext/script.so) ---
QJS_ATOMIC = $(shell echo 'int main(void){return 0;}' | \
	$(CC) -x c - -latomic -o /dev/null 2>/dev/null && echo -latomic)

# Compiled with -O2 -fno-strict-aliasing -fwrapv for fast & rock-solid ARM64 stability
ext/script/qjs-%.o: $(QUICKJS_SRC)/%.c
	$(CC) -std=gnu99 -w -fPIC -O2 -fno-strict-aliasing -fwrapv -DNDEBUG -D_GNU_SOURCE \
		-DCONFIG_VERSION=\"$$(cat $(QUICKJS_SRC)/VERSION 2>/dev/null || echo 2025)\" \
		-c -o $@ $<

ext/script/dom-js.c: ext/script/dom.js $(filter-out -%,$(QJS_OBJS))
	printf '%s\n' '#include <stdio.h>' '#include <stdlib.h>' \
		'#include <quickjs.h>' \
		'int main(int c, char **v) {' \
		'	FILE *fp = c > 1 ? fopen(v[1], "rb") : NULL;' \
		'	long n; char *s; size_t len, i; uint8_t *b;' \
		'	JSRuntime *rt; JSContext *js; JSValue f;' \
		'	if (!fp || fseek(fp, 0, SEEK_END) || (n = ftell(fp)) < 0 ||' \
		'	    fseek(fp, 0, SEEK_SET) || !(s = malloc((size_t)n + 1)) ||' \
		'	    fread(s, 1, (size_t)n, fp) != (size_t)n) return 1;' \
		'	s[n] = 0; fclose(fp);' \
		'	rt = JS_NewRuntime(); js = JS_NewContext(rt);' \
		'	JS_SetStripInfo(rt, JS_STRIP_SOURCE);' \
		'	f = JS_Eval(js, s, (size_t)n, "soie:dom.js",' \
		'		JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);' \
		'	b = JS_WriteObject(js, &len, f, JS_WRITE_OBJ_BYTECODE);' \
		'	if (!b) return 1;' \
		'	printf("#include <stddef.h>\nconst unsigned char dom_bc[] = {");' \
		'	for (i = 0; i < len; i++)' \
		'		printf("%s%u,", i % 16 ? "" : "\n\t", b[i]);' \
		'	printf("\n};\nconst size_t dom_bc_len = sizeof(dom_bc);\n");' \
		'	js_free(js, b); JS_FreeValue(js, f);' \
		'	JS_FreeContext(js); JS_FreeRuntime(rt); free(s);' \
		'	return 0;' \
		'}' | $(CC) -isystem $(QJS_INC) -x c - -x none $(QJS_OBJS) \
		-lm -lpthread $(QJS_ATOMIC) -o ext/script/dom-bc
	ASAN_OPTIONS=detect_leaks=0 ./ext/script/dom-bc $< > $@
	rm -f ext/script/dom-bc

ext/script/wamr_bridge.o: override CPPFLAGS += -isystem $(QJS_INC) $(WAMR_CPPFLAGS) $(SCRIPT_OS_CFLAGS)
ext/script/wamr_bridge.o: $(wildcard $(QJS_INC)/quickjs.h) $(wildcard $(WAMR_INC)/wasm_c_api.h)
ext/script/webaudio.o: override CPPFLAGS += -isystem $(QJS_INC) $(AUDIO_CFLAGS) $(SCRIPT_OS_CFLAGS)
ext/script/script.o: override CPPFLAGS += -isystem $(QJS_INC) $(WAMR_CPPFLAGS) $(SCRIPT_OS_CFLAGS)
ext/script/script.o: $(wildcard $(QJS_INC)/quickjs.h) $(wildcard $(WAMR_INC)/wasm_c_api.h)
ext/script/script.o ext/script/dom-js.o: $(HEADERS)
ext/script/script.o ext/script/digest.o ext/script/wamr_bridge.o: ext/script/digest.h ext/script/sab.h

ifneq ($(QJS_OBJS),)
ext/script.so: ext/script/script.o ext/script/digest.o ext/script/dom-js.o ext/script/wamr_bridge.o ext/script/webaudio.o \
	$(filter-out -%,$(QJS_OBJS)) $(filter-out -%,$(WAMR_LINK)) lib/libsoie.so.$(SOVERSION)
	$(CC) -shared $(LDFLAGS) $(RPATH) -o $@ ext/script/script.o \
		ext/script/digest.o ext/script/dom-js.o ext/script/wamr_bridge.o ext/script/webaudio.o $(QJS_OBJS) $(WAMR_LINK) \
		lib/libsoie.so.$(SOVERSION) $(AUDIO_LIBS) -lm -lpthread $(QJS_ATOMIC)
else
ext/script.so:
	@sh tools/build-quickjs.sh
endif

soie.pc: Makefile
	printf '%s\n' 'prefix=$(PREFIX)' 'libdir=$${prefix}/lib' \
		'includedir=$${prefix}/include' '' 'Name: soie' \
		'Description: TGS (Text Graphic Soie), a lightweight HTML and CSS engine' \
		'Version: $(VERSION)' 'Libs: -L$${libdir} -lsoie' \
		'Cflags: -I$${includedir}' > $@
soie-uninstalled.pc: Makefile
	printf '%s\n' 'Name: soie' \
		'Description: TGS (Text Graphic Soie), a lightweight HTML and CSS engine' \
		'Version: $(VERSION)' \
		'Libs: $(CURDIR)/lib/libsoie.so.$(SOVERSION) -Wl,-rpath,$(CURDIR)/lib' \
		'Cflags: -I$(CURDIR)/lib' > $@

tests/unit: tests/unit.o lib/libsoie.a
	$(CC) $(LDFLAGS) -o $@ tests/unit.o lib/libsoie.a $(LIBS)
tests/unit.o: $(HEADERS) $(INTERNAL)

tests/test_liboctant: liboctant/tests/test_liboctant.c liboctant/liboctant.a
	$(CC) -std=c99 -O2 -Wall -Wextra $(OCTANT_CPPFLAGS) $< liboctant/liboctant.a -o $@ $(OCTANT_LIBS)

tests/test_platform: tests/test_platform.c $(SHELL_OBJS) lib/libsoie.so.$(SOVERSION)
	$(CC) -std=c99 -O2 -Wall -Wextra $(CPPFLAGS) -Ilib -Ishell $(shell $(PKG_CONFIG) --cflags $(SHELL_PKGS)) \
		$(SHELL_EXTRA_CPPFLAGS) $(LDFLAGS) $(RPATH) $< $(SHELL_OBJS) \
		lib/libsoie.so.$(SOVERSION) $(LIBS) $(shell $(PKG_CONFIG) --libs $(SHELL_PKGS)) $(BROTLI_LIBS) $(ZSTD_LIBS) -lpthread -o $@

check: tests/unit tests/test_liboctant tools/tgs-render
	./tests/unit
	./tests/test_liboctant
	./tools/tgs-render --cols 80 --rows 24 tests/paint/images.html > /dev/null
	@if [ "$(NO_JS)" != "1" ] && [ -f ext/script.so ]; then \
		$(MAKE) --no-print-directory tests/test_platform && ./tests/test_platform; \
	fi

install: all
	mkdir -p $(DESTDIR)$(PREFIX)/lib $(DESTDIR)$(PREFIX)/include/soie $(DESTDIR)$(PREFIX)/bin
	cp lib/libsoie.a lib/libsoie.so.$(SOVERSION) liboctant/liboctant.a $(DESTDIR)$(PREFIX)/lib/
	ln -sf libsoie.so.$(SOVERSION) $(DESTDIR)$(PREFIX)/lib/libsoie.so
	cp $(HEADERS) $(OCTANT_HEADERS) $(DESTDIR)$(PREFIX)/include/soie/
	cp browser/tgs tools/tgs-render tools/soie-render $(DESTDIR)$(PREFIX)/bin/
	mkdir -p $(DESTDIR)$(EXTDIR)
	cp $(EXTS) $(wildcard ext/script.so) $(DESTDIR)$(EXTDIR)/

PKG_TAG ?= $(shell echo "$(UNAME_S)-$(UNAME_M)" | tr 'A-Z' 'a-z')
package: all
	@mkdir -p dist/tgs-$(PKG_TAG)/browser dist/tgs-$(PKG_TAG)/lib \
		dist/tgs-$(PKG_TAG)/ext dist/tgs-$(PKG_TAG)/tools
	cp browser/tgs dist/tgs-$(PKG_TAG)/browser/
	cp tools/tgs-render tools/soie-render dist/tgs-$(PKG_TAG)/tools/
	cp lib/libsoie.so.$(SOVERSION) dist/tgs-$(PKG_TAG)/lib/
	cp $(EXTS) $(wildcard ext/script.so) dist/tgs-$(PKG_TAG)/ext/
	cp README.md BUILD.md USERGUIDE.md LICENSE AUTHORS THIRD_PARTY_NOTICES.md dist/tgs-$(PKG_TAG)/
	cp -r font_octant dist/tgs-$(PKG_TAG)/
	tar -czf dist/tgs-$(VERSION)-$(PKG_TAG).tar.gz -C dist tgs-$(PKG_TAG)
	@rm -rf dist/tgs-$(PKG_TAG)
	@ls -lh dist/tgs-$(VERSION)-$(PKG_TAG).tar.gz

clean:
	rm -f lib/*.o lib/libsoie.a lib/libsoie.so.* lib/ua-css.c \
		liboctant/src/*.o liboctant/liboctant.a \
		shell/*.o browser/*.o browser/tgs \
		tools/*.o tools/soie-render tools/tgs-render \
		tests/*.o tests/unit tests/test_liboctant tests/test_platform \
		ext/*.so ext/script/*.o ext/script/dom-js.c ext/script/dom-bc *.pc

info:
	@printf 'Platform : %s (%s) [termux=%s wsl=%s]\n' "$(UNAME_S)" "$(UNAME_M)" "$(IS_TERMUX)" "$(IS_WSL)"
	@printf 'Compiler : %s (PREFIX=%s)\n' "$(CC)" "$(PREFIX)"
	@printf 'Features : NO_JS=%s NO_TTF=%s HARFBUZZ=%s TLS=%s BROTLI=%s ZSTD=%s WEBP=%s FFMPEG=%s AUDIO=%s\n' \
		"$(NO_JS)" "$(NO_TTF)" "$(HARFBUZZ)" "$(HAS_GNUTLS)" "$(HAS_BROTLI)" "$(HAS_ZSTD)" "$(HAS_WEBP)" "$(HAS_FFMPEG)" "$(AUDIO)"
	@printf 'QuickJS  : QUICKJS_SRC=%s QUICKJS=%s\n' "$(QUICKJS_SRC)" "$(QUICKJS)"
	@printf 'WAMR     : NO_WASM=%s WAMR_LIB=%s\n' "$(NO_WASM)" "$(WAMR_LIB)"

help:
	@printf '%s\n' \
	  'TGS (Text Graphic Soie) -- Pure Terminal Web Browser (Zero X11 / Wayland / GTK)' \
	  '' \
	  'Targets:' \
	  '  make                Build everything (liboctant, libsoie, tgs, tools, extensions + QuickJS)' \
	  '  make check          Run unit, liboctant, and offline terminal render tests' \
	  '  make package        Create portable release tarball in dist/' \
	  '  make install        Install binaries, libs, headers, and extensions into $(DESTDIR)$(PREFIX)' \
	  '  make info           Show detected platform, compiler, and optional library status' \
	  '  make clean          Remove build artifacts (preserves vendor/quickjs & vendor/wamr)' \
	  '  make help           Show this build summary' \
	  '' \
	  'Build Variables:' \
	  '  NO_JS=0|1              0=auto-fetch/patch/build QuickJS (default), 1=offline build without JS' \
	  '  NO_WASM=0|1            0=auto-fetch/build WAMR WebAssembly runtime (default), 1=disable WASM' \
	  '  NO_TTF=0|1             0=Octant-TTF (FreeType+HarfBuzz+FriBidi), 1=Native-only minimal build' \
	  '  AUDIO=pulse|alsa|none  Audio backend for ext/media.so (auto: pulse -> alsa -> none)' \
	  '  HARFBUZZ=0|1           Enable HarfBuzz shaping in libsoie (auto-detected via pkg-config)' \
	  '  QUICKJS_SRC=<dir>      Path to QuickJS sources (default: vendor/quickjs if present)' \
	  '  QUICKJS=<prefix>       Prefix containing system libquickjs.a/.so (default: $(PREFIX))' \
	  '  PREFIX=<dir>           Install prefix (auto: Termux usr, Homebrew, /usr/local, or /usr)' \
	  '  DESTDIR=<dir>          Staging root directory for packaging installs' \
	  '  CC=<cc> CFLAGS=...     Override C compiler and flags (default: cc, -O2 -g)' \
	  '' \
	  'Documentation: README.md (overview), BUILD.md (multi-platform builds), USERGUIDE.md (full reference)'

.PHONY: all js-auto check install package clean info help
