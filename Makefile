CC ?= cc
PREFIX ?= $(HOME)/.local
BUILD_DIR := build

CFLAGS := -std=c11 -O3 -Wall -Wextra -Wpedantic -Wno-unused-parameter \
          $(shell pkg-config --cflags sdl2 libavcodec libavutil libswscale opus)
LDFLAGS := $(shell pkg-config --libs sdl2 libavcodec libavutil libswscale opus) -lm

CLIENT_SRCS := $(wildcard client/src/*.c)
CLIENT_BIN := $(BUILD_DIR)/phone-control

SERVER_SRCS := $(wildcard server/src/dev/phonecontrol/*.java)
SERVER_DEX := $(BUILD_DIR)/phone-control-server.dex

ANDROID_HOME ?= $(firstword $(wildcard $(ANDROID_SDK_ROOT) $(HOME)/Android/Sdk /opt/android-sdk))
ANDROID_JAR ?= $(lastword $(sort $(wildcard $(ANDROID_HOME)/platforms/android-*/android.jar)))
D8 ?= $(lastword $(sort $(wildcard $(ANDROID_HOME)/build-tools/*/d8)))
JAVAC ?= $(if $(JAVA_HOME),$(JAVA_HOME)/bin/javac,javac)

.PHONY: all client server install uninstall clean

all: client server

client: $(CLIENT_BIN)

$(CLIENT_BIN): $(CLIENT_SRCS) $(wildcard client/src/*.h)
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) $(CLIENT_SRCS) -o $@ $(LDFLAGS)

server: $(SERVER_DEX)

$(SERVER_DEX): $(SERVER_SRCS)
	@test -n "$(ANDROID_JAR)" || (echo "Error: ANDROID_HOME / android.jar not found. Set ANDROID_HOME or ANDROID_JAR." && exit 1)
	@test -n "$(D8)" || (echo "Error: Android build-tools d8 not found. Set ANDROID_HOME or D8." && exit 1)
	@mkdir -p $(BUILD_DIR)/server-classes $(BUILD_DIR)/dex-out
	$(JAVAC) -source 11 -target 11 -cp "$(ANDROID_JAR)" -d $(BUILD_DIR)/server-classes $(SERVER_SRCS)
	$(D8) --min-api 29 --lib "$(ANDROID_JAR)" --output $(BUILD_DIR)/dex-out $$(find $(BUILD_DIR)/server-classes -name '*.class')
	mv $(BUILD_DIR)/dex-out/classes.dex $@

install: all
	install -Dm755 $(CLIENT_BIN) $(PREFIX)/bin/phone-control
	install -Dm644 $(SERVER_DEX) $(PREFIX)/share/phone-control/phone-control-server.dex
	install -Dm644 assets/phone-control.desktop $(PREFIX)/share/applications/phone-control.desktop
	install -Dm644 assets/phone-control.svg $(PREFIX)/share/icons/hicolor/scalable/apps/phone-control.svg
	@command -v update-desktop-database >/dev/null 2>&1 && update-desktop-database $(PREFIX)/share/applications 2>/dev/null || true
	@command -v gtk-update-icon-cache >/dev/null 2>&1 && gtk-update-icon-cache -q -t -f $(PREFIX)/share/icons/hicolor 2>/dev/null || true

uninstall:
	rm -f $(PREFIX)/bin/phone-control \
	      $(PREFIX)/share/phone-control/phone-control-server.dex \
	      $(PREFIX)/share/applications/phone-control.desktop \
	      $(PREFIX)/share/icons/hicolor/scalable/apps/phone-control.svg
	@command -v update-desktop-database >/dev/null 2>&1 && update-desktop-database $(PREFIX)/share/applications 2>/dev/null || true
	@command -v gtk-update-icon-cache >/dev/null 2>&1 && gtk-update-icon-cache -q -t -f $(PREFIX)/share/icons/hicolor 2>/dev/null || true

clean:
	rm -rf $(BUILD_DIR)
