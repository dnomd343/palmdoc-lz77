PYTHON ?= python3
CLANG_FORMAT ?= /opt/homebrew/bin/clang-format

TEST_BUILD ?= build/cpp-test
BENCH_BUILD ?= build/cpp-benchmark
BENCH_CORPUS ?= benchmarks/datasets/blocks

FORMAT_SOURCES := $(wildcard \
    include/palmdoc/*.h benchmarks/*.cc \
    tests/*.h tests/*.cc tests/support/*.h tests/support/*.cc \
    src/c_ffi/include/*.h src/c_ffi/*.cc src/c_ffi/tests/*.c src/c_ffi/benchmarks/*.cc)

.PHONY: test benchmark format

test:
	cmake -S . -B "$(TEST_BUILD)" \
		-DPALMDOC_ENABLE_TESTING=ON -DPALMDOC_ENABLE_BENCHMARK=OFF
	cmake --build "$(TEST_BUILD)" --parallel
	ctest --test-dir "$(TEST_BUILD)" --output-on-failure

benchmark: $(BENCH_CORPUS)
	cmake -S . -B "$(BENCH_BUILD)" \
		-DCMAKE_BUILD_TYPE=Release -DPALMDOC_ENABLE_TESTING=OFF -DPALMDOC_ENABLE_BENCHMARK=ON
	cmake --build "$(BENCH_BUILD)" --config Release --target palmdoc_bench --parallel
	$(PYTHON) benchmarks/bench.py --build-dir "$(BENCH_BUILD)" --corpus "$(BENCH_CORPUS)"

benchmarks/datasets/blocks:
	$(PYTHON) benchmarks/datasets/build.py

format:
	$(CLANG_FORMAT) -i $(FORMAT_SOURCES)
