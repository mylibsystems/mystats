# Makefile for MyStats: every device of the computer on the Xfce panel.
#
#     make setup      # install what the build needs (apt)
#     make install    # build, install the panel plugin and put it on the panel
#     make settings   # open the settings window        make dump   # what it measures, as text
#
SHELL := /bin/bash
.DEFAULT_GOAL := help

PREFIX ?= /usr/local
# Commit message for `make release` (Conventional Commits: feat -> minor, fix -> patch).
MSG ?= fix: release local changes
VERSION = $(shell sed -n 's/^\#define MYSTATS_VERSION "\(.*\)"/\1/p' src/version.h)
ARCH = $(shell uname -m)
BUNDLE = mystats-$(VERSION)-linux-$(ARCH)
CFLAGS ?= -Os
FLAGS = $(CFLAGS) -Wall -Wextra -Wno-unused-parameter -Isrc -DSETTINGS_CMD='"$(PREFIX)/bin/mystats-settings"' -DGPU_CAPS_CMD='"$(PREFIX)/lib/mystats/mystats_gpu_caps.py"'
CORE = src/collect.c src/config.c src/draw.c src/slow.c src/sound.c
HEADERS = $(wildcard src/*.h)
PREVIEW ?= $(HOME)/.cache/mystats/preview

.PHONY: help setup build test lint install uninstall settings dump devices preview release bump dist dist-check clean

help: ## Show this help
	@echo "MyStats $(VERSION): every device of the computer on the Xfce panel"; echo
	@grep -E '^[a-zA-Z0-9_-]+:.*?## .*$$' $(MAKEFILE_LIST) | awk 'BEGIN{FS=":.*?## "}{printf "  \033[36m%-12s\033[0m %s\n",$$1,$$2}'

setup: ## Install the dependencies (apt): the compiler, GTK 3, the Xfce panel's and the sound server's build libraries, the GTK bindings
	sudo apt-get install -y gcc make pkg-config libgtk-3-dev libxfce4panel-2.0-dev libxfce4ui-2-dev libpulse-dev \
		python3-gi gir1.2-gtk-3.0 shellcheck

build: build/libmystats.so build/mystats ## Build the panel plugin and the mystats command (C, GTK 3)

build/mystats: src/cli.c $(CORE) $(HEADERS) Makefile
	@mkdir -p build
	gcc $(FLAGS) -o $@ src/cli.c $(CORE) $$(pkg-config --cflags --libs pangocairo gio-2.0 libpulse) -lm

build/libmystats.so: src/plugin.c $(CORE) $(HEADERS) Makefile
	@mkdir -p build
	gcc $(FLAGS) -shared -fPIC -o $@ src/plugin.c $(CORE) $$(pkg-config --cflags --libs libxfce4panel-2.0 gtk+-3.0 libpulse) -lm

test: build/mystats ## Run the test-suite (a made-up /proc and /sys in a temp folder; never this computer's)
	@python3 -m unittest discover -s tests -t . -q

lint: ## Syntax of the Python and shell files, shellcheck
	@python3 -m compileall -q settings tests && bash -n install.sh
	@if command -v shellcheck >/dev/null; then shellcheck -S warning install.sh; fi

install: build ## Install the plugin, the command and the settings window, and put the plugin on the panel (asks for sudo)
	sudo MYSTATS_USER="$$USER" PREFIX="$(PREFIX)" bash install.sh

uninstall: ## Remove what `make install` installed (the settings file stays)
	sudo MYSTATS_USER="$$USER" PREFIX="$(PREFIX)" bash install.sh uninstall

settings: ## Open the settings window
	@$(PREFIX)/bin/mystats-settings

dump: build/mystats ## Print every device and its numbers
	@build/mystats --dump

devices: build/mystats ## List the devices found
	@build/mystats --devices

preview: build/mystats ## Paint the panel strip and every popup into PNG files [PREVIEW=folder]
	@mkdir -p $(PREVIEW) && build/mystats --render-panel $(PREVIEW)/panel.png && \
	for k in cpu gpu memory disk network bluetooth sound usb keyboard pointer camera battery sensors; do build/mystats --render-popup $$k $(PREVIEW)/$$k.png || true; done; \
	echo "painted into $(PREVIEW)"

release: ## Commit every change and push to main; GitHub Actions tests, bumps, builds and releases [MSG="feat: ..."]
	@git add -A
	@git diff --cached --quiet || git commit -q -m "$(MSG)"
	git pull --rebase --tags origin main
	git push origin HEAD:main
	@echo "Pushed. Watch the release: https://github.com/mylibsystems/mystats/actions/workflows/release.yml"

bump: ## Bump the version from the Conventional Commits, update CHANGELOG.md and tag (needs commitizen; CI runs it)
	cz bump --yes

dist: build ## Build dist/mystats-<version>-linux-<arch>.tar.gz: the sources of HEAD plus the built plugin, and its sha256
	@rm -rf dist/stage && mkdir -p dist/stage && \
	git archive --format=tar --prefix=$(BUNDLE)/ HEAD | tar x -C dist/stage && \
	mkdir -p dist/stage/$(BUNDLE)/prebuilt && cp build/libmystats.so build/mystats dist/stage/$(BUNDLE)/prebuilt/ && \
	tar czf dist/$(BUNDLE).tar.gz -C dist/stage $(BUNDLE) && rm -rf dist/stage && \
	(cd dist && sha256sum $(BUNDLE).tar.gz > $(BUNDLE).tar.gz.sha256) && \
	echo "built dist/$(BUNDLE).tar.gz"

dist-check: ## Unpack the bundle into dist/check and smoke-test it (checksum, versions, the built command, a rebuild)
	@(cd dist && sha256sum -c $(BUNDLE).tar.gz.sha256) && \
	rm -rf dist/check && mkdir -p dist/check && tar xzf dist/$(BUNDLE).tar.gz -C dist/check && \
	cd dist/check/$(BUNDLE) && test "$$(prebuilt/mystats --version)" = "$(VERSION)" && \
	test "$$(python3 settings/mystats_settings.py --version)" = "$(VERSION)" && \
	prebuilt/mystats --defaults >/dev/null && test -s prebuilt/libmystats.so && \
	$(MAKE) -s help >/dev/null && $(MAKE) -s build lint && test "$$(build/mystats --version)" = "$(VERSION)" && \
	echo "dist-check OK ($(VERSION))"

clean: ## Remove what was built
	rm -rf build dist
