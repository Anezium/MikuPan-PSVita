#!/usr/bin/env python3
"""Compare the actual Vita grid predicate with per-point evaluation on a host."""

import os
from pathlib import Path
import subprocess
import tempfile


def main():
    root = Path(__file__).resolve().parents[1]
    source = (root / "src/graphics/graph2d/effect_obj.cpp").read_text(encoding="utf-8")
    projection = source[source.index("static inline void PartsDeformGridSTQ"):
                        source.index("static inline void dummy1")]
    grid = source[source.index("static inline int PartsDeformIsFinite"):
                  source.index("static int PartsDeformClipHasUsableW")]
    code = r"""
#include <cassert>
#include <cmath>
#include <cstring>
#include <random>
using std::isfinite;
using sceVu0FVECTOR = float[4];
float g_vu0_stq_params[3][4], g_vu0_stq_matrix[4][4];
void Vu0Func0000(float *out, float *v) { std::memcpy(out, v, sizeof(sceVu0FVECTOR)); }
""" + projection + grid + r"""
int main() {
    std::mt19937 rng(1717);
    auto noise = [&] { return (int(rng() % 8193) - 4096) / 4096.f; };
    int shortcuts = 0, fallbacks = 0;
    for (int n = 0; n < 10000; ++n) {
        sceVu0FVECTOR vertices[289], stq[289];
        float dx = noise(), dy = noise(), y = -8 * dy;
        for (int row = 0; row < 17; ++row, y += dy) {
            float x = -8 * dx;
            for (int col = 0; col < 17; ++col, x += dx) {
                auto &v = vertices[17 * row + col];
                v[0] = x; v[1] = y; v[2] = 0; v[3] = 1;
            }
        }
        g_vu0_stq_params[0][2] = noise();
        g_vu0_stq_params[2][2] = n % 31 ? 1.f : -1.f;
        g_vu0_stq_params[2][3] = 0.0625f;
        auto &m = g_vu0_stq_matrix;
        m[0][3] = noise(); m[1][3] = noise(); m[2][3] = noise();
        m[3][3] = noise() * 8;
        if (n % 11 == 0) m[3][3] = 6250000.f;
        if (n % 17 == 0) m[3][3] = 0.f;
        if (n % 53 == 0) m[3][3] = NAN;
        if (n % 71 == 0) m[2][3] = INFINITY;
        auto *result = PreparePartsGridSTQ(stq, vertices, 17, 17);
        result ? ++fallbacks : ++shortcuts;
        for (int i = 0; i < 289; ++i) {
            sceVu0FVECTOR reference;
            PartsDeformGridSTQ(reference, vertices[i]);
            if (result) assert(std::memcmp(result[i], reference, sizeof(reference)) == 0);
            else assert(isfinite(reference[2]) && reference[2] > 1.e-8f);
        }
    }
#ifdef __vita__
    assert(shortcuts && fallbacks);
#else
    assert(!shortcuts && fallbacks);
#endif
}
"""
    with tempfile.TemporaryDirectory() as work:
        path = Path(work) / "grid.cpp"
        path.write_text(code, encoding="utf-8")
        for defines in ([], ["-D__vita__=1"]):
            exe = Path(work) / ("grid.exe" if os.name == "nt" else "grid")
            subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-O2",
                            *defines, str(path), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)
    print("10,000 grids per path passed on the host")


if __name__ == "__main__":
    main()
