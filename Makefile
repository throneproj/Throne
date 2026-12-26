# Builds Throne against the Qt 6 of this system: make, then sudo make install.
# The installation guide lists the packages each distribution needs, under "Build from source".

PREFIX ?= /usr/local
JOBS ?= $(shell nproc 2>/dev/null || echo 2)
# RULESETS=0 leaves out the route presets and their rule-sets, which Throne then downloads on first use.
RULESETS ?= 1
CMAKE_FLAGS ?=

BUILD := $(CURDIR)/build
LIBDIR := $(PREFIX)/lib/throne
SRSLIST_URL := https://raw.githubusercontent.com/throneproj/routeprofiles/rule-set/srslist.h

# Distributions set GOTOOLCHAIN=local; auto lets an older go download the version core/go.mod asks for.
export GOTOOLCHAIN ?= auto

.PHONY: all check gui go-tools core test-go install uninstall clean

all: gui core $(if $(filter 1,$(RULESETS)),$(BUILD)/rule-sets)

check:
	@[ "$$(uname -s)" = Linux ] || { echo "This Makefile builds Throne for Linux" >&2; exit 1; }
	@for tool in cmake go protoc curl; do \
		command -v $$tool >/dev/null || { echo "$$tool not found: install the packages the installation guide lists" >&2; exit 1; }; \
	done
	@v=$$(GOTOOLCHAIN=local go env GOVERSION | sed 's/^go//'); \
	[ "$$(printf '%s\n' 1.21 "$$v" | sort -V | head -n1)" = 1.21 ] || { echo "Go $$v is too old: Go 1.21 or newer is needed" >&2; exit 1; }

gui: check $(BUILD)/srslist.h
	cmake -S . -B "$(BUILD)" -DCMAKE_BUILD_TYPE=Release -DNKR_PACKAGE=ON -DINPUT_VERSION="$$(sed -n 's/^#### *//p' CHANGELOG.md | head -n1 | tr -d '\r ')" $(CMAKE_FLAGS)
	cmake --build "$(BUILD)" --parallel $(JOBS)

go-tools: check
	@command -v patch >/dev/null || { echo "patch is needed to build sing-box" >&2; exit 1; }
	cd core && GOBIN="$(BUILD)/gobin" go install google.golang.org/protobuf/cmd/protoc-gen-go && \
		GOBIN="$(BUILD)/gobin" GOTOOLCHAIN=$$(go env GOVERSION) go install google.golang.org/grpc/cmd/protoc-gen-go-grpc@v1.6.2

test-go: go-tools
	PATH="$(BUILD)/gobin:$$PATH" bash script/test_go.sh -count=1 -race

# script/build_go.sh is the release builds' recipe. CRONET_PUREGO loads NaiveProxy's libcronet.so from next to the core.
core: go-tools
	PATH="$(BUILD)/gobin:$$PATH" GOOS=linux GOARCH=$$(go env GOARCH) DEST="$(BUILD)/core" NO_UPDATER=1 CRONET_PUREGO=1 \
		bash script/build_go.sh

$(BUILD)/srslist.h:
	mkdir -p "$(BUILD)"
	curl -fLsS --retry 3 -o "$@.tmp" "$(SRSLIST_URL)"
	mv "$@.tmp" "$@"

$(BUILD)/rule-sets: | $(BUILD)/srslist.h
	rm -rf "$@.tmp"
	bash script/fetch_rulesets.sh "$@.tmp" "$(BUILD)/srslist.h"
	mv "$@.tmp" "$@"

install:
	@[ -x "$(BUILD)/Throne" ] && [ -x "$(BUILD)/core/ThroneCore" ] || { echo "Nothing to install: run make first" >&2; exit 1; }
	install -Dm755 "$(BUILD)/Throne" "$(DESTDIR)$(LIBDIR)/Throne"
	install -Dm755 "$(BUILD)/core/ThroneCore" "$(DESTDIR)$(LIBDIR)/ThroneCore"
	install -Dm755 "$(BUILD)/core/ThroneDefguard" "$(DESTDIR)$(LIBDIR)/ThroneDefguard"
	install -Dm644 "$(BUILD)/core/libcronet.so" "$(DESTDIR)$(LIBDIR)/libcronet.so"
	[ ! -d "$(BUILD)/rule-sets" ] || install -Dm644 -t "$(DESTDIR)$(LIBDIR)/rule-sets" "$(BUILD)"/rule-sets/*
	install -d "$(DESTDIR)$(PREFIX)/bin" "$(DESTDIR)$(PREFIX)/share/applications"
	ln -sf "$(LIBDIR)/Throne" "$(DESTDIR)$(PREFIX)/bin/throne"
	install -Dm644 res/public/Throne.png "$(DESTDIR)$(PREFIX)/share/icons/hicolor/512x512/apps/throne.png"
	printf '%s\n' '[Desktop Entry]' 'Type=Application' 'Name=Throne' \
		'Comment=Qt based cross-platform GUI proxy configuration manager (backend: sing-box)' \
		'Exec=$(LIBDIR)/Throne' 'Icon=throne' 'Terminal=false' 'Categories=Network;' 'StartupWMClass=Throne' \
		>"$(DESTDIR)$(PREFIX)/share/applications/Throne.desktop"

uninstall:
	rm -f "$(DESTDIR)$(PREFIX)/bin/throne" "$(DESTDIR)$(PREFIX)/share/applications/Throne.desktop" \
		"$(DESTDIR)$(PREFIX)/share/icons/hicolor/512x512/apps/throne.png"
	rm -rf "$(DESTDIR)$(LIBDIR)"

clean:
	rm -rf "$(BUILD)"
