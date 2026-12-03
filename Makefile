CC ?= cc
PYTHON ?= python3
BUILD ?= build
FONT_DIR ?= /usr/share/fonts/truetype/noto
CFLAGS ?= -O2
CPPFLAGS += -Isrc -I$(BUILD)
WARN = -std=c11 -Wall -Wextra
PLAYER_LIBS ?= -lasound -lsndfile -lncursesw -lm -pthread
PREPARE_LIBS ?= -lsndfile -lm

PLAYER_OBJECTS = $(addprefix $(BUILD)/,player.o audio.o anlz.o cues.o transport.o display.o midi.o surface.o mouse.o)

.PHONY: all clean
all: $(BUILD)/needleframe $(BUILD)/needleframe-prepare

$(BUILD):
	mkdir -p $@

$(BUILD)/font-atlas.h: tools/build-font.py | $(BUILD)
	$(PYTHON) $< $@ --font-dir "$(FONT_DIR)"

$(BUILD)/surface.o: $(BUILD)/font-atlas.h

$(BUILD)/%.o: src/%.c | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) -MMD -MP -c $< -o $@

$(BUILD)/needleframe: $(PLAYER_OBJECTS)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(PLAYER_LIBS)

$(BUILD)/needleframe-prepare: $(BUILD)/prepare.o
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(PREPARE_LIBS)

clean:
	rm -f $(addprefix $(BUILD)/,needleframe needleframe-prepare font-atlas.h prepare.o) $(PLAYER_OBJECTS) $(wildcard $(BUILD)/*.d)

-include $(wildcard $(BUILD)/*.d)
