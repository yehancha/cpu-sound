CC      := clang
CFLAGS  := -std=c11 -Wall -Wextra -Werror -O2 -Isrc
LDFLAGS := -framework AudioToolbox -framework CoreFoundation -framework IOKit -lm

TARGET  := cpu-sound
TEST_BIN := build/test_cpu_sound

SRCS := src/main.c src/cli.c src/sliding_window.c src/cpu_monitor.c src/engine_synth.c src/adaptive_trans.c src/audio_output.c src/thermal_monitor.c src/fan_temp.c
HDRS := src/cli.h src/sliding_window.h src/cpu_monitor.h src/engine_synth.h src/adaptive_trans.h src/audio_output.h src/thermal_monitor.h src/fan_temp.h
TEST_SRCS := tests/test_cpu_sound.c src/cli.c src/sliding_window.c src/cpu_monitor.c src/engine_synth.c src/adaptive_trans.c src/thermal_monitor.c src/fan_temp.c

.PHONY: all test clean run

all: $(TARGET)

$(TARGET): $(SRCS) $(HDRS)
	$(CC) $(CFLAGS) $(SRCS) -o $(TARGET) $(LDFLAGS)

$(TEST_BIN): $(TEST_SRCS) $(HDRS)
	@mkdir -p build
	$(CC) $(CFLAGS) $(TEST_SRCS) -o $(TEST_BIN) -framework CoreFoundation -framework IOKit -lm

test: $(TEST_BIN)
	./$(TEST_BIN)

run: $(TARGET)
	./$(TARGET)

clean:
	rm -rf $(TARGET) build
