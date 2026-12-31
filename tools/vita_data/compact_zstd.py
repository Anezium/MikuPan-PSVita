"""One independent Zstandard frame per chunk, with a portable CLI fallback."""
import ctypes
import ctypes.util
import shutil
import subprocess


def compressor(level=9):
    try:
        from compression import zstd
        return lambda data: zstd.compress(data, level=level)
    except ImportError:
        pass
    try:
        import zstandard
        return zstandard.ZstdCompressor(level=level).compress
    except ImportError:
        pass

    # Avoid a process per 64 KiB on older Linux distributions.
    library = ctypes.util.find_library("zstd")
    if library:
        lib = ctypes.CDLL(library)
        size = ctypes.c_size_t
        lib.ZSTD_compress.argtypes = [ctypes.c_void_p, size, ctypes.c_void_p, size, ctypes.c_int]
        lib.ZSTD_compress.restype = size
        lib.ZSTD_isError.argtypes = [size]
        lib.ZSTD_isError.restype = ctypes.c_uint

        def compress(data):
            buf = ctypes.create_string_buffer(len(data) * 2 + 256)
            length = lib.ZSTD_compress(buf, len(buf), data, len(data), level)
            if lib.ZSTD_isError(length):
                raise ValueError("ZSTD_compress failed")
            return buf.raw[:length]
        return compress

    exe = shutil.which("zstd")
    if not exe:
        raise RuntimeError("Use Python 3.14+, install zstandard, or install zstd")
    return lambda data: subprocess.run([exe, "-q", "-c", f"-{level}"], input=data,
                                       stdout=subprocess.PIPE, check=True).stdout
