BUILD_DIR ?= build
OUTPUT_DIR ?= results
CMAKE_FLAGS ?= -DCMAKE_BUILD_TYPE=Release
NPROC := $(shell nproc 2>/dev/null || echo 4)

.PHONY: all build test run clean help

all: build

build:
	cmake -S . -B $(BUILD_DIR) $(CMAKE_FLAGS)
	cmake --build $(BUILD_DIR) -j$(NPROC)

test: build
	ctest --test-dir $(BUILD_DIR) --output-on-failure

run: test
	./$(BUILD_DIR)/yubi_mm --output-dir $(OUTPUT_DIR)

clean:
	rm -rf $(BUILD_DIR) results/*.csv

help:
	@echo "Available targets:"
	@echo "  make build  - Configure and compile C++17 targets in $(BUILD_DIR)/"
	@echo "  make test   - Build and run all 12 CTest suites"
	@echo "  make run    - Build, run all tests, and execute full benchmark (OUTPUT_DIR=$(OUTPUT_DIR))"
	@echo "  make clean  - Remove $(BUILD_DIR)/ and generated results/*.csv"
	@echo "  make help   - Display this help message"
