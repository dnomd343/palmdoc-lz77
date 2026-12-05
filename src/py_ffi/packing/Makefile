PY_SOURCES := src/palmdoc_lz77/ tests/ ../benchmarks/
BENCH_ARGS ?= --in-process --processes 1 --values 3 --warmups 1 --min-time 0.04

.PHONY: check format test benchmark build

check:
	uv run --only-dev ruff check --config pyproject.toml $(PY_SOURCES) pyproject.toml
	uv run --only-dev ruff format --check --config pyproject.toml $(PY_SOURCES)
	uv run --only-dev ty check $(PY_SOURCES)

format:
	uv run --only-dev ruff format --config pyproject.toml $(PY_SOURCES)

test:
	uv run pytest

benchmark:
	uv run python ../benchmarks/bench_codec.py $(BENCH_ARGS)

build:
	uv build
	uvx twine check --strict dist/*.tar.gz dist/*.whl
