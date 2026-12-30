// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <vector>
#include "DbyRotation.h"

int main() {
    for (unsigned r : {1u, 2u}) {
        int x = 0, y = 0;
        dbyLogicalTouch(r, x, y);
        assert(x == (r == 1 ? 0 : 30479));
        assert(y == (r == 1 ? 20319 : 0));
        constexpr unsigned w = 17, h = 35, pitch = h + 3;
        std::vector<uint32_t> pixels(w*h), result(pitch*w, 0xffffffff);
        for (unsigned i = 0; i < pixels.size(); ++i) pixels[i] = i;
        dbyPresentRotated(result.data(), pixels.data(), w, h, pitch, r);
        for (unsigned j = 0; j < h; ++j)
            for (unsigned i = 0; i < w; ++i) {
                unsigned ox = r == 1 ? h-1-j : j;
                unsigned oy = r == 1 ? i : w-1-i;
                assert(result[oy*pitch+ox] == pixels[j*w+i]);
            }
        for (unsigned row = 0; row < w; ++row)
            for (unsigned col = h; col < pitch; ++col)
                assert(result[row*pitch+col] == 0xffffffff);
    }
    puts("PASS both rotations, touch origin, partial tiles and stride padding");
}
