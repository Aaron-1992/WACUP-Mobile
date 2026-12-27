CXX ?= g++
CXXFLAGS ?= -std=c++17 -Wall -Wextra -pedantic -pthread
CPPFLAGS ?= -Iinclude
CORE_SOURCES := src/midi.cpp src/converter.cpp

.PHONY: all test clean

all: build/chip8bit-native

build/chip8bit-native: $(CORE_SOURCES) src/cli.cpp src/main.cpp
	@mkdir -p build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $^ -o $@

build/chip8bit-core-tests: $(CORE_SOURCES) tests.cpp
	@mkdir -p build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $^ -o $@

test: build/chip8bit-core-tests
	./build/chip8bit-core-tests

clean:
	rm -rf build
