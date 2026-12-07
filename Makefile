# Default: build and test YOUR implementation (./spsc_queue.hpp).
# `make solution` / `make solution-tsan` test the reference in solution/ instead.

CXX      ?= g++
CXXFLAGS := -std=c++20 -O2 -g -Wall -Wextra -Wpedantic -Wconversion -Wno-sign-conversion -pthread
TSAN_CXX := clang++
SRC      := tests/test_spsc.cpp
IMPL     ?= .

BUILD := build

.PHONY: all test part2 tsan asan solution solution-tsan clean

all: test

test: $(BUILD)/test_p1
	$(abspath $<)

part2: $(BUILD)/test_p2
	$(abspath $<)

# halt_on_error: a data race is a test failure, not just a warning.
tsan: $(BUILD)/test_tsan
	TSAN_OPTIONS="halt_on_error=1 $$TSAN_OPTIONS" $(abspath $<)

asan: $(BUILD)/test_asan
	$(abspath $<)

solution:
	$(MAKE) --no-print-directory part2 IMPL=solution BUILD=build/solution

solution-tsan:
	$(MAKE) --no-print-directory tsan IMPL=solution BUILD=build/solution

$(BUILD)/test_p1: $(SRC) $(IMPL)/spsc_queue.hpp | $(BUILD)
	$(CXX) $(CXXFLAGS) -I$(IMPL) $(SRC) -o $@

$(BUILD)/test_p2: $(SRC) $(IMPL)/spsc_queue.hpp | $(BUILD)
	$(CXX) $(CXXFLAGS) -DSPSC_PART2 -I$(IMPL) $(SRC) -o $@

# GCC's libtsan isn't installed on every distro; clang's is self-contained.
$(BUILD)/test_tsan: $(SRC) $(IMPL)/spsc_queue.hpp | $(BUILD)
	$(TSAN_CXX) $(CXXFLAGS) -O1 -fsanitize=thread -DSPSC_TSAN -DSPSC_PART2 -I$(IMPL) $(SRC) -o $@

$(BUILD)/test_asan: $(SRC) $(IMPL)/spsc_queue.hpp | $(BUILD)
	$(CXX) $(CXXFLAGS) -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -DSPSC_TSAN -DSPSC_PART2 -I$(IMPL) $(SRC) -o $@

$(BUILD):
	mkdir -p $@

clean:
	rm -rf build
