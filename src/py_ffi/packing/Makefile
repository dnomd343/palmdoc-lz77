PY_SOURCES := src/palmdoc_lz77/

.PHONY: check format build

check:
	uv run --only-dev ruff check $(PY_SOURCES) pyproject.toml
	uv run --only-dev ruff format --check $(PY_SOURCES)
	uv run --only-dev ty check $(PY_SOURCES)

format:
	uv run --only-dev ruff format $(PY_SOURCES)

build:
	uv build
	uvx twine check --strict dist/*.tar.gz dist/*.whl
