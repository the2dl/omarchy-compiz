# Convenience wrapper around CMake.
#
#   make               build build/omarchy-compiz.so
#   make install       install the plugin to ~/.local/lib/hyprland, the
#                      omarchy-compiz-ctl tool to ~/.local/bin and the bar
#                      widget to ~/.config/omarchy/plugins/omarchy-compiz
#   make reload        install, then unload + load it in the running Hyprland
#   make install-menu  add the Window Effects rows to the Omarchy menu
#   make unload        unload it from the running Hyprland
#   make uninstall     unload and remove everything `install` and
#                      `install-menu` put in place (not your config)
#   make clean

PLUGIN      := omarchy-compiz.so
BUILD_DIR   := build
INSTALL_DIR ?= $(HOME)/.local/lib/hyprland
TARGET      := $(INSTALL_DIR)/$(PLUGIN)
BIN_DIR     ?= $(HOME)/.local/bin
WIDGET_DIR  ?= $(HOME)/.config/omarchy/plugins/omarchy-compiz

.PHONY: all build install install-menu reload unload uninstall clean check-version

all: build

$(BUILD_DIR)/CMakeCache.txt: CMakeLists.txt
	cmake -S . -B $(BUILD_DIR) -DCMAKE_BUILD_TYPE=Release -DOMARCHY_COMPIZ_INSTALL_DIR=$(INSTALL_DIR)

build: $(BUILD_DIR)/CMakeCache.txt
	cmake --build $(BUILD_DIR) -j$$(nproc)

# Hyprland refuses (and we refuse) a plugin built against other headers than
# the running compositor. Catch that before touching the live session.
check-version:
	@running=$$(hyprctl version -j 2>/dev/null | sed -n 's/.*"commit": *"\([0-9a-f]*\)".*/\1/p' | head -1); \
	headers=$$(sed -n 's/.*GIT_COMMIT_HASH *"\([0-9a-f]*\)".*/\1/p' /usr/include/hyprland/src/version.h | head -1); \
	if [ -n "$$running" ] && [ "$$running" != "$$headers" ]; then \
		echo "Running Hyprland ($$running) != installed headers ($$headers)."; \
		echo "Log out and back in after a Hyprland update, then rebuild."; exit 1; \
	fi

# `install` unlinks the old file first, so the running Hyprland keeps its
# mapping of the old inode and dlopen() later sees the new one.
install: build
	install -Dm755 $(BUILD_DIR)/$(PLUGIN) $(TARGET)
	install -Dm755 tools/omarchy-compiz-ctl $(BIN_DIR)/omarchy-compiz-ctl
	install -Dm755 tools/omarchy-compiz-weather $(BIN_DIR)/omarchy-compiz-weather
	rm -rf $(WIDGET_DIR) && mkdir -p $(dir $(WIDGET_DIR)) && cp -r shell-plugin $(WIDGET_DIR)
	@echo "Installed $(TARGET)"

install-menu:
	tools/install-menu

reload: check-version install
	-hyprctl plugin unload $(TARGET) >/dev/null 2>&1
	hyprctl plugin load $(TARGET)

unload:
	hyprctl plugin unload $(TARGET)

uninstall:
	-hyprctl plugin unload $(TARGET) >/dev/null 2>&1
	rm -f $(TARGET) $(BIN_DIR)/omarchy-compiz-ctl $(BIN_DIR)/omarchy-compiz-weather
	rm -rf $(WIDGET_DIR)
	tools/install-menu --remove
	@echo "Removed. Take the hl.plugin.load line and omarchy_compiz block out of looknfeel.lua yourself."

clean:
	rm -rf $(BUILD_DIR)
