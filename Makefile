VERSION := 0.1.0
PREFIX ?= $(HOME)/.local
CFLAGS ?= -O2 -g
BUILD := build

DEPS := libpipewire-0.3
WARN := -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers
ALL_CFLAGS := -std=gnu17 -DVERSION='"$(VERSION)"' $(WARN) $(CFLAGS) $(shell pkg-config --cflags $(DEPS)) \
	-DPLAYER_PATH='"$(PREFIX)/share/orpheus/orpheus-player.jar"'
LIBS := $(shell pkg-config --libs $(DEPS)) -lm -pthread

SRC := main session adb clock memory
OBJ := $(SRC:%=$(BUILD)/%.o)
PLAYER := $(BUILD)/orpheus-player.jar

all: $(BUILD)/orpheus $(PLAYER)

$(BUILD)/orpheus: $(OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LIBS)

$(BUILD)/%.o: linux/src/%.c $(wildcard linux/src/*.h) Makefile | $(BUILD)
	$(CC) $(ALL_CFLAGS) -c -o $@ $<

$(PLAYER): $(wildcard android/src/dev/orpheus/*.java) android/build.sh | $(BUILD)
	./android/build.sh $(abspath $@)

$(BUILD):
	mkdir -p $@

UNITS ?= $(HOME)/.config/systemd/user

install: all
	install -Dm755 $(BUILD)/orpheus $(DESTDIR)$(PREFIX)/bin/orpheus
	install -Dm644 $(PLAYER) $(DESTDIR)$(PREFIX)/share/orpheus/orpheus-player.jar
	mkdir -p $(DESTDIR)$(UNITS)
	sed 's|@PREFIX@|$(PREFIX)|' linux/systemd/orpheus.service > $(DESTDIR)$(UNITS)/orpheus.service

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/orpheus $(DESTDIR)$(PREFIX)/share/orpheus/orpheus-player.jar \
		$(DESTDIR)$(UNITS)/orpheus.service

VOLUME_TEST := tests/VolumeTest.java $(addprefix android/src/dev/orpheus/,VolumeKeeper.java Protocol.java)

# Silent: runs against a private PipeWire without a sound card.
check: $(BUILD)/orpheus $(BUILD)/slow_threads.so
	$(CC) -Wall -O2 -o $(BUILD)/test_clock tests/test_clock.c linux/src/clock.c -lm
	$(BUILD)/test_clock
	$(CC) -Wall -O2 -o $(BUILD)/test_memory tests/test_memory.c linux/src/memory.c
	$(BUILD)/test_memory
	mkdir -p $(BUILD)/volume
	javac -d $(BUILD)/volume $(VOLUME_TEST)
	java -cp $(BUILD)/volume dev.orpheus.VolumeTest
	python3 tests/test_stream.py

$(BUILD)/slow_threads.so: tests/slow_threads.c | $(BUILD)
	$(CC) -Wall -O2 -shared -fPIC -o $@ $<

clean:
	rm -rf $(BUILD)

# Packages for a release, in dist/. See .github/workflows/release.yml.
source deb rpm appimage:
	./packaging/build.sh $@ $(VERSION)

.PHONY: source deb rpm appimage all install uninstall check clean
