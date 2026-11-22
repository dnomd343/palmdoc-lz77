PYTHON ?= python3
BENCH_BUILD ?= build/benchmark
BENCH_CORPUS ?= benchmarks/datasets/blocks
TEST_CMAKE_ARGS ?=

.PHONY: test benchmark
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
