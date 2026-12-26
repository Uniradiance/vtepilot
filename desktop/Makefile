CXX ?= g++
INSTALL_ROOT ?= $(DESTDIR)/usr/local
OUT := ../build/desktop
# Both main.cpp and existing Distrobox configs locate resources beside the executable.
PROGRAM := ../vtepilot
CORE := $(filter-out ../src/panel.cpp,$(wildcard ../src/*.cpp))
OBJ := $(patsubst ../src/%.cpp,$(OUT)/%.o,$(CORE))
DEPS := md4c jsoncpp libutf8proc yaml-cpp gtk4
ifeq ($(shell pkg-config --exists vte-2.91-gtk4 && echo yes),)
VTE_ROOT ?= $(if $(wildcard $(OUT)/include/vte-2.91-gtk4/vte/vte.h),$(OUT))
endif
ifneq ($(VTE_ROOT),)
VTE_CFLAGS := -I$(VTE_ROOT)/include/vte-2.91-gtk4
VTE_LIBS := -L$(VTE_ROOT)/lib -l:libvte-2.91-gtk4.so.0 -Wl,-rpath,'$$ORIGIN/build/desktop/lib:$$ORIGIN/../lib/vtepilot'
else
VTE_CFLAGS := $(shell pkg-config --cflags vte-2.91-gtk4 2>/dev/null)
VTE_LIBS := $(shell pkg-config --libs vte-2.91-gtk4 2>/dev/null)
endif
CPPFLAGS += -I../src $(shell pkg-config --cflags md4c jsoncpp libutf8proc yaml-cpp)
CXXFLAGS ?= -O2 -g1
CXXFLAGS += -std=c++20 -Wall -Wextra -Wpedantic -Wformat=2 -Wshadow -Werror=return-type
LDLIBS += $(VTE_LIBS) $(shell pkg-config --libs $(DEPS)) -lutil

.PHONY: all install-files clean
all: $(PROGRAM)
install-files:
	install -Dm755 $(PROGRAM) "$(INSTALL_ROOT)/bin/vtepilot"
	install -Dm644 window.css "$(INSTALL_ROOT)/share/vtepilot/desktop/window.css"
ifneq ($(VTE_ROOT),)
	install -Dm755 "$(VTE_ROOT)/lib/libvte-2.91-gtk4.so.0" "$(INSTALL_ROOT)/lib/vtepilot/libvte-2.91-gtk4.so.0"
endif
$(PROGRAM): $(OBJ) $(OUT)/window.o Makefile
	$(CXX) $(LDFLAGS) $(filter %.o,$^) $(LDLIBS) -o $@
$(OUT)/window.o: window.cpp | $(OUT)
	@test -n "$(VTE_CFLAGS)" || { echo '需要 vte4（vte-2.91-gtk4）' >&2; exit 1; }
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(shell pkg-config --cflags gtk4) $(VTE_CFLAGS) -MMD -MP -c $< -o $@
$(OUT)/main.o: override CPPFLAGS += -DVTEPILOT_DESKTOP
$(OUT)/main.o: Makefile
$(OUT)/%.o: ../src/%.cpp | $(OUT)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -MMD -MP -c $< -o $@
$(OUT):
	mkdir -p $@
clean:
	$(RM) $(OBJ) $(OBJ:.o=.d) $(OUT)/window.o $(OUT)/window.d $(TEST_PROGRAMS) $(PROGRAM)
-include $(OBJ:.o=.d) $(OUT)/window.d
-include ../tests/desktop.mk
