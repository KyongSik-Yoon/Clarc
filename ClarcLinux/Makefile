APP := clarc-linux
APP_ID := com.idealapp.ClarcLinux
PREFIX ?= $(HOME)/.local
BINDIR := $(PREFIX)/bin
DATADIR := $(PREFIX)/share
DESKTOP_DIR := $(DATADIR)/applications
ICON_THEME_DIR := $(DATADIR)/icons/hicolor
ICON_SOURCE_DIR := ../Clarc/Assets.xcassets/AppIcon.appiconset
ICON_SIZES := 16 32 64 128 256 512 1024
BUILD_DIR := build
SRC := $(filter-out src/main.c,$(wildcard src/*.c))
APP_SRC := src/main.c $(SRC)
OBJ := $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(APP_SRC))
TEST_SRC := tests/clarc_linux_tests.c $(SRC)
TEST_OBJ := $(patsubst tests/%.c,$(BUILD_DIR)/tests/%.o,$(patsubst src/%.c,$(BUILD_DIR)/%.o,$(TEST_SRC)))
PKGS := gtk4 json-glib-1.0 libsecret-1
CFLAGS ?= -O2 -g
GTKSOURCEVIEW_PKG := $(shell pkg-config --exists gtksourceview-5 && echo gtksourceview-5)
ifneq ($(GTKSOURCEVIEW_PKG),)
PKGS += $(GTKSOURCEVIEW_PKG)
CFLAGS += -DCLARC_WITH_GTKSOURCEVIEW=1
endif
GHOSTTY_DEPS_DIR ?= $(CURDIR)/.deps
GHOSTTY_SUBMODULE_ROOT := $(abspath $(CURDIR)/third_party/ghostty)
GHOSTTY_DEPS_ROOT := $(abspath $(GHOSTTY_DEPS_DIR)/ghostty)
GHOSTTY_SIBLING_ROOT := $(abspath $(CURDIR)/../../limux/ghostty)
GHOSTTY_DEFAULT_ROOT := $(GHOSTTY_SUBMODULE_ROOT)
GHOSTTY_CANDIDATE_ROOTS := $(GHOSTTY_SUBMODULE_ROOT) $(GHOSTTY_DEPS_ROOT) $(GHOSTTY_SIBLING_ROOT)
GHOSTTY_DISCOVERED_ROOT := $(firstword $(foreach root,$(GHOSTTY_CANDIDATE_ROOTS),$(if $(wildcard $(root)/zig-out/include/ghostty.h),$(if $(wildcard $(root)/vendor/glad/src/gl.c),$(if $(wildcard $(root)/zig-out/lib/libghostty.so $(root)/zig-out/lib/ghostty-internal.so),$(if $(shell grep -q "linux = 3" "$(root)/src/apprt/embedded.zig" 2>/dev/null && echo yes),$(root)))))))
GHOSTTY_ROOT ?= $(if $(GHOSTTY_DISCOVERED_ROOT),$(GHOSTTY_DISCOVERED_ROOT),$(GHOSTTY_DEFAULT_ROOT))
GHOSTTY_BOOTSTRAP_ROOT ?= $(GHOSTTY_SUBMODULE_ROOT)
GHOSTTY_SOURCE := $(if $(filter $(GHOSTTY_SUBMODULE_ROOT),$(GHOSTTY_ROOT)),ClarcLinux submodule,$(if $(filter $(GHOSTTY_DEPS_ROOT),$(GHOSTTY_ROOT)),ClarcLinux .deps fallback,$(if $(filter $(GHOSTTY_SIBLING_ROOT),$(GHOSTTY_ROOT)),sibling limux fallback,custom override)))
GHOSTTY_URL ?= https://github.com/am-will/ghostty.git
GHOSTTY_REF ?= 81ab8ffa90185221782baf785e85387321e16f8d
GHOSTTY_BUILD_FLAGS ?= -Dapp-runtime=none -Doptimize=ReleaseFast -Dcpu=baseline
GHOSTTY_INCLUDE := $(GHOSTTY_ROOT)/zig-out/include
GHOSTTY_LIB_DIR := $(GHOSTTY_ROOT)/zig-out/lib
GHOSTTY_GLAD_SRC := $(GHOSTTY_ROOT)/vendor/glad/src/gl.c
GHOSTTY_GLAD_INCLUDE := $(GHOSTTY_ROOT)/vendor/glad/include
GHOSTTY_LIB_SO := $(firstword $(wildcard $(GHOSTTY_LIB_DIR)/libghostty.so) $(wildcard $(GHOSTTY_LIB_DIR)/ghostty-internal.so))
GHOSTTY_LIB_LINK := $(if $(filter libghostty.so,$(notdir $(GHOSTTY_LIB_SO))),-lghostty,-l:$(notdir $(GHOSTTY_LIB_SO)))
GHOSTTY_HAS_CLIPBOARD_HAS_TEXT := $(shell if [ -f "$(GHOSTTY_INCLUDE)/ghostty.h" ] && grep -q "clipboard_has_text_cb" "$(GHOSTTY_INCLUDE)/ghostty.h"; then echo 1; fi)
GHOSTTY_HAS_DISPLAY_REALIZED := $(shell if [ -n "$(GHOSTTY_LIB_SO)" ] && command -v nm >/dev/null 2>&1 && nm -D "$(GHOSTTY_LIB_SO)" 2>/dev/null | grep -q " ghostty_surface_display_realized$$"; then echo 1; fi)
GHOSTTY_EXTRA_OBJ :=
ifneq ($(wildcard $(GHOSTTY_INCLUDE)/ghostty.h),)
ifneq ($(GHOSTTY_LIB_SO),)
ifneq ($(wildcard $(GHOSTTY_GLAD_SRC)),)
CFLAGS += -DCLARC_WITH_GHOSTTY=1 -DCLARC_GHOSTTY_ROOT=\"$(GHOSTTY_ROOT)\" -I$(GHOSTTY_INCLUDE) -I$(GHOSTTY_GLAD_INCLUDE)
ifeq ($(GHOSTTY_HAS_CLIPBOARD_HAS_TEXT),1)
CFLAGS += -DCLARC_GHOSTTY_HAS_CLIPBOARD_HAS_TEXT=1
endif
ifeq ($(GHOSTTY_HAS_DISPLAY_REALIZED),1)
CFLAGS += -DCLARC_GHOSTTY_HAS_DISPLAY_REALIZED=1
endif
LDFLAGS += -L$(GHOSTTY_LIB_DIR) -Wl,-rpath,$(GHOSTTY_LIB_DIR) $(GHOSTTY_LIB_LINK) -lepoxy
GHOSTTY_EXTRA_OBJ := $(BUILD_DIR)/ghostty-glad.o
endif
endif
endif
CFLAGS += -std=c11 -Wall -Wextra -Wpedantic -D_GNU_SOURCE $(shell pkg-config --cflags $(PKGS))
LDFLAGS += $(shell pkg-config --libs $(PKGS)) -lutil

.PHONY: all build clean run check test install uninstall ghostty ghostty-build ghostty-status
all: $(BUILD_DIR)/$(APP)
build: all

ghostty:
	GHOSTTY_URL="$(GHOSTTY_URL)" GHOSTTY_REF="$(GHOSTTY_REF)" GHOSTTY_BUILD_FLAGS="$(GHOSTTY_BUILD_FLAGS)" scripts/build-ghostty.sh "$(GHOSTTY_BOOTSTRAP_ROOT)"

ghostty-build: ghostty
	$(MAKE) clean
	$(MAKE) build GHOSTTY_ROOT="$(GHOSTTY_BOOTSTRAP_ROOT)"

ghostty-status:
	@echo "Ghostty root: $(GHOSTTY_ROOT)"
	@echo "Ghostty source: $(GHOSTTY_SOURCE)"
	@if [ -f "$(GHOSTTY_INCLUDE)/ghostty.h" ] && [ -n "$(GHOSTTY_LIB_SO)" ] && [ -f "$(GHOSTTY_GLAD_SRC)" ]; then \
		echo "Embedded Ghostty: enabled ($(notdir $(GHOSTTY_LIB_SO)))"; \
	else \
		echo "Embedded Ghostty: disabled (run 'make ghostty-build' or set GHOSTTY_ROOT=/path/to/ghostty)"; \
	fi

$(BUILD_DIR)/.dir:
	mkdir -p $(BUILD_DIR) $(BUILD_DIR)/tests
	touch $@

$(BUILD_DIR)/%.o: src/%.c | $(BUILD_DIR)/.dir
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/tests/%.o: tests/%.c | $(BUILD_DIR)/.dir
	$(CC) $(CFLAGS) -Isrc -c $< -o $@

$(BUILD_DIR)/ghostty-glad.o: $(GHOSTTY_GLAD_SRC) | $(BUILD_DIR)/.dir
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/$(APP): $(OBJ) $(GHOSTTY_EXTRA_OBJ)
	$(CC) $(OBJ) $(GHOSTTY_EXTRA_OBJ) -o $@ $(LDFLAGS)

$(BUILD_DIR)/clarc-linux-tests: $(TEST_OBJ) $(GHOSTTY_EXTRA_OBJ)
	$(CC) $(TEST_OBJ) $(GHOSTTY_EXTRA_OBJ) -o $@ $(LDFLAGS)

run: all
	./$(BUILD_DIR)/$(APP)

check: all
	./$(BUILD_DIR)/$(APP) --version

test: $(BUILD_DIR)/clarc-linux-tests
	./$(BUILD_DIR)/clarc-linux-tests

clean:
	rm -rf $(BUILD_DIR)


install: all
	install -Dm755 $(BUILD_DIR)/$(APP) "$(DESTDIR)$(BINDIR)/$(APP)"
	install -Dm644 $(APP_ID).desktop "$(DESTDIR)$(DESKTOP_DIR)/$(APP_ID).desktop"
	for size in $(ICON_SIZES); do \
		install -Dm644 "$(ICON_SOURCE_DIR)/$${size}-mac.png" "$(DESTDIR)$(ICON_THEME_DIR)/$${size}x$${size}/apps/$(APP_ID).png"; \
	done
	@if command -v gtk-update-icon-cache >/dev/null 2>&1; then \
		gtk-update-icon-cache -q -t -f "$(DESTDIR)$(ICON_THEME_DIR)" || true; \
	fi
	@if command -v update-desktop-database >/dev/null 2>&1; then \
		update-desktop-database -q "$(DESTDIR)$(DESKTOP_DIR)" || true; \
	fi

uninstall:
	rm -f "$(DESTDIR)$(BINDIR)/$(APP)"
	rm -f "$(DESTDIR)$(DESKTOP_DIR)/$(APP_ID).desktop"
	for size in $(ICON_SIZES); do \
		rm -f "$(DESTDIR)$(ICON_THEME_DIR)/$${size}x$${size}/apps/$(APP_ID).png"; \
	done
	@if command -v gtk-update-icon-cache >/dev/null 2>&1; then \
		gtk-update-icon-cache -q -t -f "$(DESTDIR)$(ICON_THEME_DIR)" || true; \
	fi
