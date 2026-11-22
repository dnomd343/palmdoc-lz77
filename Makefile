PYTHON ?= python3
CLANG_FORMAT ?= /opt/homebrew/bin/clang-format
FORMAT_SOURCES := $(wildcard include/palmdoc/*.h tests/*.h tests/*.cc tests/support/*.h tests/support/*.cc benchmarks/*.cc)
BENCH_BUILD ?= build/benchmark
BENCH_CORPUS ?= benchmarks/datasets/blocks
TEST_CMAKE_ARGS ?=

.PHONY: test benchmark format
test:
	cmake -S . -B build -DPALMDOC_ENABLE_TESTING=ON -DPALMDOC_ENABLE_BENCHMARK=OFF $(TEST_CMAKE_ARGS)
	cmake --build build --parallel
	ctest --test-dir build --output-on-failure

benchmark: $(BENCH_CORPUS)
	@cmake -S . -DCMAKE_MESSAGE_LOG_LEVEL=WARNING -B "$(BENCH_BUILD)" -DCMAKE_BUILD_TYPE=Release -DPALMDOC_ENABLE_TESTING=OFF -DPALMDOC_ENABLE_BENCHMARK=ON
	@cmake --build "$(BENCH_BUILD)" --config Release --parallel > /dev/null
	$(PYTHON) benchmarks/run.py --build-dir "$(BENCH_BUILD)" --corpus "$(BENCH_CORPUS)"

benchmarks/datasets/blocks:
	$(PYTHON) benchmarks/datasets/build.py

format:
	$(CLANG_FORMAT) -i $(FORMAT_SOURCES)
