PYTHON ?= python3
PROJECT_ROOT := ../..

TEST_BUILD ?= $(PROJECT_ROOT)/build/c-test

.PHONY: test

test:
	cmake -S "$(PROJECT_ROOT)" -B "$(TEST_BUILD)" \
		-DPALMDOC_ENABLE_TESTING=ON -DPALMDOC_ENABLE_BENCHMARK=OFF -DPALMDOC_C_FFI=ON
	cmake --build "$(TEST_BUILD)" --target palmdoc_c_test --parallel
	ctest --test-dir "$(TEST_BUILD)" -L '^c_ffi$$' --output-on-failure
