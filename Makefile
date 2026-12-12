CMAKE ?= cmake
PYTHON ?= python3
CLANG_FORMAT ?= clang-format
LLVM_COV ?= xcrun llvm-cov
LLVM_PROFDATA ?= xcrun llvm-profdata

TEST_BUILD ?= build/cpp-test
FUZZ_BUILD ?= build/cpp-fuzz
BENCH_BUILD ?= build/cpp-benchmark
COVERAGE_BUILD ?= build/cpp-coverage

.DEFAULT_GOAL := test
.PHONY: format test fuzz datasets benchmark coverage

format: FORMAT_DIRS := include benchmarks tests src
format:
	find $(FORMAT_DIRS) \
		-type d -name target -prune -o \
		-type f \( -name '*.h' -o -name '*.cc' -o -name '*.c' \) \
		-exec $(CLANG_FORMAT) -i {} +

test:
	$(CMAKE) -S . -B "$(TEST_BUILD)" -DPALMDOC_ENABLE_TESTING=ON
	$(CMAKE) --build "$(TEST_BUILD)" --target palmdoc_test --parallel
	"$(TEST_BUILD)/palmdoc_test"

fuzz: FUZZ_RUNS ?= 300000
fuzz: FUZZ_MAX_LEN ?= 16384
fuzz:
	$(CMAKE) -S . -B "$(FUZZ_BUILD)" -DCMAKE_BUILD_TYPE=RelWithDebInfo -DPALMDOC_ENABLE_FUZZING=ON
	$(CMAKE) --build "$(FUZZ_BUILD)" --config RelWithDebInfo --target palmdoc_fuzz --parallel
	"$(FUZZ_BUILD)/palmdoc_fuzz" -runs=$(FUZZ_RUNS) -max_len=$(FUZZ_MAX_LEN)

DATASETS ?= benchmarks/datasets/blocks
datasets:
	$(PYTHON) benchmarks/datasets/build.py --output "$(DATASETS)"

benchmark: datasets
	$(CMAKE) -S . -B "$(BENCH_BUILD)" -DCMAKE_BUILD_TYPE=Release -DPALMDOC_ENABLE_BENCHMARK=ON
	$(CMAKE) --build "$(BENCH_BUILD)" --config Release --target palmdoc_bench --parallel
	$(PYTHON) benchmarks/bench.py --build-dir "$(BENCH_BUILD)" --corpus "$(DATASETS)"

coverage: COVERAGE_RAW = $(COVERAGE_BUILD)/coverage.profraw
coverage: COVERAGE_PROFILE = $(COVERAGE_BUILD)/coverage.profdata
coverage: COVERAGE_ARGS = -instr-profile="$(COVERAGE_PROFILE)" "$(CURDIR)/include/palmdoc/palmdoc_lz77.h"
coverage:
	$(CMAKE) -S . -B "$(COVERAGE_BUILD)" -DPALMDOC_ENABLE_TESTING=ON \
		-DCMAKE_CXX_FLAGS="-fprofile-instr-generate -fcoverage-mapping"
	$(CMAKE) --build "$(COVERAGE_BUILD)" --target palmdoc_test --parallel

	LLVM_PROFILE_FILE="$(COVERAGE_RAW)" "$(COVERAGE_BUILD)/palmdoc_test"
	$(LLVM_PROFDATA) merge -sparse "$(COVERAGE_RAW)" -o "$(COVERAGE_PROFILE)"
	$(LLVM_COV) report "$(COVERAGE_BUILD)/palmdoc_test" $(COVERAGE_ARGS)
	$(LLVM_COV) show "$(COVERAGE_BUILD)/palmdoc_test" $(COVERAGE_ARGS) -format=html -show-branches=count \
		-output-dir="$(COVERAGE_BUILD)/report"
	@printf 'Coverage report: %s\n' "$(abspath $(COVERAGE_BUILD))/report/index.html"
