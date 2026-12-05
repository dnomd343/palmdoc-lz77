PYTHON ?= python3
PROJECT_ROOT := ../..

TEST_BUILD ?= $(PROJECT_ROOT)/build/c-test
BENCH_BUILD ?= $(PROJECT_ROOT)/build/c-benchmark
BENCH_CORPUS ?= $(PROJECT_ROOT)/benchmarks/datasets/blocks

.PHONY: test benchmark

test:
	cmake -S "$(PROJECT_ROOT)" -B "$(TEST_BUILD)" \
		-DPALMDOC_ENABLE_TESTING=ON -DPALMDOC_ENABLE_BENCHMARK=OFF -DPALMDOC_C_FFI=ON
	cmake --build "$(TEST_BUILD)" --target palmdoc_c_test --parallel
	ctest --test-dir "$(TEST_BUILD)" -L '^c_ffi$$' --output-on-failure

benchmark: $(BENCH_CORPUS)
	cmake -S "$(PROJECT_ROOT)" -B "$(BENCH_BUILD)" \
		-DCMAKE_BUILD_TYPE=Release -DPALMDOC_ENABLE_TESTING=OFF -DPALMDOC_ENABLE_BENCHMARK=ON -DPALMDOC_C_FFI=ON
	cmake --build "$(BENCH_BUILD)" --config Release --target palmdoc_c_bench --parallel
	$(PYTHON) benchmarks/run.py \
		--build-dir "$(BENCH_BUILD)" --corpus "$(BENCH_CORPUS)"

$(PROJECT_ROOT)/benchmarks/datasets/blocks:
	$(PYTHON) "$(PROJECT_ROOT)/benchmarks/datasets/build.py"
