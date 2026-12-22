// Standalone host tests for Adreno 640 hardware LRZ layout and pass state machine.
//
// SPDX-License-Identifier: MIT
#include <cstdio>
#include <cstdlib>

#include "hakios-metal/lrz.hpp"

using namespace hakios::metal::a6xx;
using namespace hakios::metal::render;

namespace {

int gFailures = 0;

void checkImpl(bool ok, const char* expr, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL lrz_test.cpp:%d: %s\n", line, expr);
        gFailures++;
    }
}

#define CHECK(expr) checkImpl((expr), #expr, __LINE__)

void testLayoutMath() {
    // 1x MSAA (8x8 tiles): Xiaomi Pad 5 native 2560x1600
    const LrzLayout l1 = computeLrzLayout(2560, 1600, 1);
    CHECK(l1.valid);
    CHECK(l1.blockW == 8 && l1.blockH == 8);
    CHECK(l1.width == 320 && l1.height == 200);
    CHECK(l1.pitchBytes == 768);        // ceil(320*2 / 256)*256
    CHECK(l1.alignedHeight == 208);     // ceil(200 / 16)*16
    CHECK(l1.arrayPitchBytes == 768u * 208u);
    CHECK(l1.fastClearOk);              // 159,744 <= 262,144
    CHECK(l1.fastClearBytes == 512u);
    CHECK(l1.fastClearOffset == l1.arrayPitchBytes);
    CHECK((l1.fastClearOffset & 255u) == 0);
    CHECK((l1.totalBytes & 4095u) == 0);

    // 4x MSAA (4x4 tiles): 1024x768
    const LrzLayout l4 = computeLrzLayout(1024, 768, 4);
    CHECK(l4.valid);
    CHECK(l4.blockW == 4 && l4.blockH == 4);
    CHECK(l4.width == 256 && l4.height == 192);
    CHECK(l4.pitchBytes == 512);
    CHECK(l4.alignedHeight == 192);
    CHECK(l4.arrayPitchBytes == 512u * 192u);
    CHECK(l4.fastClearOk);

    // Register encoding round-trip
    const uint32_t pitchWord = lrzBufferPitchWord(l1.pitchBytes, l1.arrayPitchBytes);
    CHECK(((pitchWord & A6XX_GRAS_LRZ_BUFFER_PITCH_PITCH__MASK) >> A6XX_GRAS_LRZ_BUFFER_PITCH_PITCH__SHIFT)
          << A6XX_GRAS_LRZ_BUFFER_PITCH_PITCH__SCALE == l1.pitchBytes);
    CHECK(((pitchWord & A6XX_GRAS_LRZ_BUFFER_PITCH_ARRAY_PITCH__MASK) >> A6XX_GRAS_LRZ_BUFFER_PITCH_ARRAY_PITCH__SHIFT)
          << A6XX_GRAS_LRZ_BUFFER_PITCH_ARRAY_PITCH__SCALE == l1.arrayPitchBytes);

    // Invalid inputs
    CHECK(!computeLrzLayout(0, 100, 1).valid);
    CHECK(!computeLrzLayout(100, 100, 3).valid);
}

void testStandardLessPassAndDiscardAndFlip() {
    const LrzLayout layout = computeLrzLayout(1280, 800, 1);
    CHECK(layout.valid && layout.fastClearOk);

    // Non-cleared pass or non-0/1 clear depth does not activate fast-clear LRZ
    CHECK(!beginLrzPass(layout, 0x100000ull, false, 1.0).valid);
    CHECK(!beginLrzPass(layout, 0x100000ull, true, 0.5).valid);

    LrzPassState s = beginLrzPass(layout, 0x100000ull, true, 1.0);
    CHECK(s.valid && s.fastClearEnabled && s.dir == LrzDirection::kUnknown);

    // Draw 1: opaque LESS + write -> enables LRZ test + LRZ write, locks direction to LESS
    LrzDrawInput d1{};
    d1.hasDepth = true;
    d1.depthTest = true;
    d1.depthWrite = true;
    d1.depthCompare = FUNC_LESS;
    const LrzDrawResult r1 = evaluateLrzDraw(s, d1);
    CHECK(r1.enabled && r1.writeEnabled && !r1.invalidated);
    CHECK((r1.grasLrzCntl & A6XX_GRAS_LRZ_CNTL_ENABLE) != 0);
    CHECK((r1.grasLrzCntl & A6XX_GRAS_LRZ_CNTL_LRZ_WRITE) != 0);
    CHECK((r1.grasLrzCntl & A6XX_GRAS_LRZ_CNTL_FC_ENABLE) != 0);
    CHECK((r1.grasLrzCntl & A6XX_GRAS_LRZ_CNTL_GREATER) == 0);
    CHECK(r1.rbLrzCntl == A6XX_RB_LRZ_CNTL_ENABLE);
    CHECK(s.dir == LrzDirection::kLess);

    // Draw 2: alpha-tested (hasKill) LEQUAL + depthWrite -> LRZ read-only test (EARLY_LRZ_LATE_Z), no LRZ_WRITE
    LrzDrawInput d2 = d1;
    d2.depthCompare = FUNC_LEQUAL;
    d2.fsHasKill = true;
    const LrzDrawResult r2 = evaluateLrzDraw(s, d2);
    CHECK(r2.enabled && !r2.writeEnabled && !r2.invalidated);
    CHECK((r2.grasLrzCntl & A6XX_GRAS_LRZ_CNTL_ENABLE) != 0);
    CHECK((r2.grasLrzCntl & A6XX_GRAS_LRZ_CNTL_LRZ_WRITE) == 0);
    CHECK(s.valid);

    // Draw 3: EQUAL depth test (e.g. Z-prepass shading pass) -> LRZ read-only test
    LrzDrawInput d3{};
    d3.hasDepth = true;
    d3.depthTest = true;
    d3.depthWrite = false;
    d3.depthCompare = FUNC_EQUAL;
    const LrzDrawResult r3 = evaluateLrzDraw(s, d3);
    CHECK(r3.enabled && !r3.writeEnabled && !r3.invalidated);

    // Draw 4: stencil write active -> LRZ disabled for this draw, but pass remains valid
    LrzDrawInput d4 = d1;
    d4.stencilEnabled = true;
    d4.stencilWrites = true;
    const LrzDrawResult r4 = evaluateLrzDraw(s, d4);
    CHECK(!r4.enabled && !r4.invalidated && s.valid);

    // Draw 5: visibility occlusion query -> LRZ disabled for this draw, pass remains valid
    LrzDrawInput d5 = d1;
    d5.hasVisibilityQuery = true;
    const LrzDrawResult r5 = evaluateLrzDraw(s, d5);
    CHECK(!r5.enabled && !r5.invalidated && s.valid);

    // Draw 6: direction flip to GREATER -> invalidates LRZ for the rest of the pass
    LrzDrawInput d6 = d1;
    d6.depthCompare = FUNC_GREATER;
    const LrzDrawResult r6 = evaluateLrzDraw(s, d6);
    CHECK(!r6.enabled && r6.invalidated && !s.valid && s.dir == LrzDirection::kInvalid);

    // Draw 7: subsequent normal LESS draw stays disabled because pass LRZ is invalidated
    const LrzDrawResult r7 = evaluateLrzDraw(s, d1);
    CHECK(!r7.enabled && r7.grasLrzCntl == 0 && r7.rbLrzCntl == 0);
}

void testReverseZAndInvalidationRules() {
    const LrzLayout layout = computeLrzLayout(800, 600, 1);

    // Reverse-Z pass: clearDepth = 0.0, GEQUAL + depthWrite -> sets GREATER bit
    LrzPassState s = beginLrzPass(layout, 0x200000ull, true, 0.0);
    CHECK(s.valid);

    LrzDrawInput rev{};
    rev.hasDepth = true;
    rev.depthTest = true;
    rev.depthWrite = true;
    rev.depthCompare = FUNC_GEQUAL;
    const LrzDrawResult r = evaluateLrzDraw(s, rev);
    CHECK(r.enabled && r.writeEnabled);
    CHECK((r.grasLrzCntl & A6XX_GRAS_LRZ_CNTL_GREATER) != 0);
    CHECK(s.dir == LrzDirection::kGreater);

    // ALWAYS + depthWrite invalidates LRZ
    LrzDrawInput alwaysWrite = rev;
    alwaysWrite.depthCompare = FUNC_ALWAYS;
    const LrzDrawResult ra = evaluateLrzDraw(s, alwaysWrite);
    CHECK(!ra.enabled && ra.invalidated && !s.valid);

    // FS writing frag_depth + depthWrite invalidates LRZ
    LrzPassState s2 = beginLrzPass(layout, 0x200000ull, true, 1.0);
    LrzDrawInput fsDepth{};
    fsDepth.hasDepth = true;
    fsDepth.depthTest = true;
    fsDepth.depthWrite = true;
    fsDepth.depthCompare = FUNC_LESS;
    fsDepth.fsWritesDepth = true;
    const LrzDrawResult rfd = evaluateLrzDraw(s2, fsDepth);
    CHECK(!rfd.enabled && rfd.invalidated && !s2.valid);
}

}  // namespace

int main() {
    testLayoutMath();
    testStandardLessPassAndDiscardAndFlip();
    testReverseZAndInvalidationRules();
    if (gFailures != 0) {
        std::fprintf(stderr, "lrz_test: %d failure(s)\n", gFailures);
        return 1;
    }
    std::printf("{\"passed\":true,\"tests\":3}\n");
    return 0;
}
