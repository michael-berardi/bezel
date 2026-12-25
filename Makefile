.PHONY: all test install dist clean

PREFIX ?= /usr/local
CLACK ?= clack

all:
	mkdir -p build
	$(CLACK) build --release -o build/bezel .

test: all
	./tests/run_tests.sh

install: all
	mkdir -p $(PREFIX)/bin $(PREFIX)/share/bezel/platform/macos $(PREFIX)/share/bezel/platform/linux $(PREFIX)/share/bezel/platform/windows/webview2 $(PREFIX)/share/bezel/runtime $(PREFIX)/share/bezel/src
	cp build/bezel $(PREFIX)/bin/bezel
	cp clack.toml $(PREFIX)/share/bezel/clack.toml
	cp src/main.cl src/desktop.cl $(PREFIX)/share/bezel/src/
	cp runtime/bezel.js $(PREFIX)/share/bezel/runtime/bezel.js
	cp platform/bezel_platform.h platform/bezel_update.h platform/bezel_clack_bridge.c $(PREFIX)/share/bezel/platform/
	cp platform/macos/bezel_macos.m $(PREFIX)/share/bezel/platform/macos/
	cp platform/linux/bezel_linux.c $(PREFIX)/share/bezel/platform/linux/
	cp platform/windows/bezel_win.c platform/windows/webview2_shim.h platform/windows/*.in platform/windows/bundle.sh $(PREFIX)/share/bezel/platform/windows/
	cp platform/windows/webview2/WebView2.h platform/windows/webview2/LICENSE.txt platform/windows/webview2/README.md $(PREFIX)/share/bezel/platform/windows/webview2/

# Release archive: the binary plus the platform sources `bezel build` needs.
dist:
	./tests/package.sh

clean:
	rm -rf build dist .clack-out bench/tmp
