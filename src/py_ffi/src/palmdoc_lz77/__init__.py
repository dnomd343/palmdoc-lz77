from ._core import compress as compress
from ._core import compress_blocks as compress_blocks
from ._core import decompress as decompress
from ._core import decompress_blocks as decompress_blocks
from ._version import __version__ as __version__

__all__ = ['__version__', 'compress', 'compress_blocks', 'decompress', 'decompress_blocks']
