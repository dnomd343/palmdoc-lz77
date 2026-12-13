"""Generate deterministic boundary inputs for the codec verifier."""

import sys
from pathlib import Path
from random import Random


def main():
    root = Path(sys.argv[1])
    root.mkdir(exist_ok=True)
    random = Random(38)
    for size in (0, 1, 2, 3, 7, 8, 9, 2046, 2047, 2048, 2049, 65535, 65536):
        if size < 10:
            data = bytes(random.randrange(256) for _ in range(size))
        else:
            prefix = bytes(random.randrange(256) for _ in range(2047))
            data = (prefix * (size // len(prefix) + 1))[:size]
        (root / f'{size}.raw').write_bytes(data)


if __name__ == '__main__':
    main()
