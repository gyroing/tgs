CC      ?= cc
AR      ?= ar
CFLAGS  ?= -std=c99 -O2 -Wall -Wextra -Iinclude
LDLIBS   = -lm

# NO_TTF=1: zero external dependencies (native terminal font + octant images + native edit)
# NO_TTF=0: enables FreeType + HarfBuzz + FriBidi proportional TTF octant rendering
NO_TTF  ?= 1

ifeq ($(NO_TTF),1)
  CFLAGS += -DOCTANT_NO_TTF
else
  TTF_CFLAGS := $(shell pkg-config --cflags freetype2 harfbuzz fribidi)
  TTF_LIBS   := $(shell pkg-config --libs freetype2 harfbuzz fribidi)
  CFLAGS     += $(TTF_CFLAGS)
  LDLIBS     += $(TTF_LIBS)
endif

BUILD = build

OBJ_COMMON = $(BUILD)/octant_common.o
OBJ_IMG    = $(BUILD)/octant_img.o
OBJ_TEXT   = $(BUILD)/octant_text.o
OBJ_EDIT   = $(BUILD)/octant_edit.o

LIBS = $(BUILD)/liboctant_common.a \
       $(BUILD)/liboctant_img.a \
       $(BUILD)/liboctant_text.a \
       $(BUILD)/liboctant_edit.a \
       $(BUILD)/liboctant.a

CLIS = $(BUILD)/octant_img \
       $(BUILD)/octant_text \
       $(BUILD)/octant_edit

all: $(LIBS)

cli: $(CLIS)

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/%.o: src/%.c | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/liboctant_common.a: $(OBJ_COMMON)
	$(AR) rcs $@ $^

$(BUILD)/liboctant_img.a: $(OBJ_IMG) $(OBJ_COMMON)
	$(AR) rcs $@ $^

$(BUILD)/liboctant_text.a: $(OBJ_TEXT) $(OBJ_COMMON)
	$(AR) rcs $@ $^

$(BUILD)/liboctant_edit.a: $(OBJ_EDIT) $(OBJ_TEXT) $(OBJ_COMMON)
	$(AR) rcs $@ $^

$(BUILD)/liboctant.a: $(OBJ_COMMON) $(OBJ_IMG) $(OBJ_TEXT) $(OBJ_EDIT)
	$(AR) rcs $@ $^

$(BUILD)/octant_img: cli/octant_img_cli.c $(BUILD)/liboctant_img.a
	$(CC) $(CFLAGS) $< $(BUILD)/liboctant_img.a -o $@ $(LDLIBS)

$(BUILD)/octant_text: cli/octant_text_cli.c $(BUILD)/liboctant_text.a
	$(CC) $(CFLAGS) $< $(BUILD)/liboctant_text.a -o $@ $(LDLIBS)

$(BUILD)/octant_edit: cli/octant_edit_cli.c $(BUILD)/liboctant_edit.a
	$(CC) $(CFLAGS) $< $(BUILD)/liboctant_edit.a -o $@ $(LDLIBS)

test: $(BUILD)/liboctant.a
	$(CC) $(CFLAGS) tests/test_liboctant.c $(BUILD)/liboctant.a -o $(BUILD)/test_liboctant $(LDLIBS)
	./$(BUILD)/test_liboctant

clean:
	rm -rf $(BUILD)

.PHONY: all cli test clean
