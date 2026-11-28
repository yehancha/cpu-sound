CC      := clang
CFLAGS  := -std=c11 -Wall -Wextra -Werror -O2 -Isrc
LDFLAGS := -framework AudioToolbox -framework CoreFoundation -lm

TARGET  := cpu-sound
TEST_BIN := build/test_cpu_sound

SRCS := src/main.c src/cli.c src/cpu_monitor.c src/engine_synth.c src/audio_output.c src/thermal_monitor.c
TEST_SRCS := tests/test_cpu_sound.c src/cli.c src/cpu_monitor.c src/engine_synth.c src/thermal_monitor.c

.PHONY: all test clean run

all: $(TARGET)

$(TARGET): $(SRCS)
	$(CC) $(CFLAGS) $(SRCS) -o $(TARGET) $(LDFLAGS)

$(TEST_BIN): $(TEST_SRCS)
	@mkdir -p build
	$(CC) $(CFLAGS) $(TEST_SRCS) -o $(TEST_BIN) -lm

test: $(TEST_BIN)
	./$(TEST_BIN)

run: $(TARGET)
	./$(TARGET)

clean:
	rm -rf $(TARGET) build
