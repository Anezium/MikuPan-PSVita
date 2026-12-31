"""One independent Zstandard frame per chunk, with a portable CLI fallback."""
import ctypes
import ctypes.util
import shutil
import subprocess
import tempfile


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
        try:
            lib = ctypes.CDLL(library)
            size = ctypes.c_size_t
            lib.ZSTD_compress.argtypes = [ctypes.c_void_p, size, ctypes.c_void_p, size, ctypes.c_int]
            lib.ZSTD_compress.restype = size
            lib.ZSTD_isError.argtypes = [size]
            lib.ZSTD_isError.restype = ctypes.c_uint
        except (OSError, AttributeError):
            pass
        else:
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
    return lambda data: subprocess.run([exe, "-q", "-c", f"-{level}", f"--stream-size={len(data)}"], input=data,
                                       stdout=subprocess.PIPE, check=True).stdout


def decompressor():
    """Bound the output of each independent frame, including damaged input."""
    try:
        from compression import zstd

        def decode(data, limit):
            decoder = zstd.ZstdDecompressor(options={zstd.DecompressionParameter.window_log_max: 17})
            try:
                raw = decoder.decompress(data, limit + 1)
            except zstd.ZstdError as exc:
                raise ValueError("Invalid Zstandard frame") from exc
            if len(raw) > limit or not decoder.eof or decoder.unused_data:
                raise ValueError("Invalid Zstandard frame size")
            return raw
        return decode
    except ImportError:
        pass
    try:
        import zstandard
        ctx = zstandard.ZstdDecompressor(max_window_size=131072)

        def decode(data, limit):
            try:
                if zstandard.frame_content_size(data) > limit:
                    raise ValueError("Invalid Zstandard frame size")
                return ctx.decompress(data, max_output_size=limit, allow_extra_data=False)
            except zstandard.ZstdError as exc:
                raise ValueError("Invalid Zstandard frame") from exc
        return decode
    except ImportError:
        pass
    library = ctypes.util.find_library("zstd")
    if library:
        try:
            lib = ctypes.CDLL(library)
            size = ctypes.c_size_t
            lib.ZSTD_decompress.argtypes = [ctypes.c_void_p, size, ctypes.c_void_p, size]
            lib.ZSTD_decompress.restype = size
        except (OSError, AttributeError):
            pass
        else:
            def decode(data, limit):
                buf = ctypes.create_string_buffer(limit)
                n = lib.ZSTD_decompress(buf, limit, data, len(data))
                if n > limit:
                    raise ValueError("Invalid Zstandard frame")
                return buf.raw[:n]
            return decode
    exe = shutil.which("zstd")
    if not exe:
        raise RuntimeError("Use Python 3.14+, install zstandard, or install zstd")

    def decode(data, limit):
        # A corrupt frame can fill stdout before all of stdin is consumed.
        with tempfile.TemporaryFile() as src:
            src.write(data)
            src.seek(0)
            with subprocess.Popen([exe, "-qdc", "-M1MB"], stdin=src, stdout=subprocess.PIPE) as proc:
                raw = proc.stdout.read(limit + 1)
                if len(raw) > limit:
                    proc.kill()
                if proc.wait() or len(raw) > limit:
                    raise ValueError("Invalid Zstandard frame")
                return raw
    return decode
