CXX ?= g++
PREFIX ?= /usr/local
INSTALL_ROOT = $(DESTDIR)$(PREFIX)
PKGS := md4c jsoncpp libutf8proc yaml-cpp vterm
CPPFLAGS += $(shell pkg-config --cflags $(PKGS))
CXXFLAGS ?= -O2 -g1
CXXFLAGS += -std=c++20 -Wall -Wextra -Wpedantic -Wformat=2 -Wshadow -Werror=return-type
LDLIBS += $(shell pkg-config --libs $(PKGS)) -lutil
SRC := $(sort $(wildcard src/*.cpp))
OBJ := $(patsubst src/%.cpp,build/%.o,$(SRC))
LAUNCHERS := agents/container agents/bwrap agents/distrobox
TEMPLATES := config.example.json examples/deepseek.json examples/llama-cpp.json \
             examples/unsloth.json examples/fastflowlm.json examples/ollama.json \
             examples/bwrap.json examples/distrobox.json
LICENSE_FILES := LICENSE THIRD_PARTY_NOTICES.md \
                 licenses/md4c.md licenses/jsoncpp.txt licenses/utf8proc.md licenses/yaml-cpp.txt \
                 licenses/libvterm.txt licenses/pcre2.md licenses/sljit.txt \
                 licenses/graphene.txt licenses/harfbuzz.txt licenses/deepseek-harness.txt licenses/yaml.txt \
                 licenses/LGPL-2.0.txt licenses/LGPL-2.1.txt licenses/LGPL-3.0.txt licenses/GPL-3.0.txt \
                 licenses/MPL-1.1.txt licenses/Apache-2.0.txt
DATA := $(LICENSE_FILES) shell/bash.rc shell/zsh/.zshenv shell/zsh/.zshrc \
        agents/Containerfile agents/coach.yml agents/stream.yml agents/distrobox.yml \
        agents/stream.mjs agents/search.mjs agents/history.mjs agents/search-link.mjs \
        agents/model-link.mjs agents/api-link.mjs agents/models.mjs agents/distrobox-env.mjs \
        $(TEMPLATES) examples/README.md examples/plugin.json examples/plugin.mjs \
        README.md agents/README.md docs/tui.md docs/preview.png docs/tui-right.png docs/tui-sessions.png docs/protocol.md \
        desktop/README.md $(wildcard desktop/*.png)

.PHONY: all clean install dist desktop vtepilot tui install-desktop install-tui install-data
all: desktop
tui: vtepilot-tui
desktop: vtepilot
vtepilot:
	$(MAKE) -C desktop
vtepilot-tui: $(OBJ)
	$(CXX) $(LDFLAGS) $^ $(LDLIBS) -o $@
build/%.o: src/%.cpp | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -MMD -MP -c $< -o $@
build:
	mkdir -p $@
install: install-desktop
install-desktop: desktop install-data
	$(MAKE) -C desktop install-files INSTALL_ROOT="$(if $(filter /%,$(INSTALL_ROOT)),,$(CURDIR)/)$(INSTALL_ROOT)"
install-tui: vtepilot-tui install-data
	install -Dm755 vtepilot-tui "$(INSTALL_ROOT)/bin/vtepilot-tui"
install-data:
	set -e; for f in $(DATA); do \
	    install -Dm644 "$$f" "$(INSTALL_ROOT)/share/vtepilot/$$f"; done
	set -e; for f in $(LAUNCHERS); do \
	    install -Dm755 "$$f" "$(INSTALL_ROOT)/share/vtepilot/$$f"; done
dist: | build
	tar --transform='s,^,vtepilot/,' -czf build/vtepilot-source.tar.gz \
	    Makefile .clang-format .gitignore vtepilot-window src/*.cpp src/*.hpp \
	    desktop/Makefile desktop/window.cpp desktop/*.hpp desktop/window.css \
	    $(LAUNCHERS) $(DATA)
clean:
	$(MAKE) -C desktop clean
	$(RM) $(OBJ) $(OBJ:.o=.d) $(TEST_PROGRAMS) build/vtepilot-source.tar.gz vtepilot-tui
-include $(OBJ:.o=.d)
-include tests/local.mk
