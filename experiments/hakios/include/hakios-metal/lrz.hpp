// hakios-metal: Adreno 640 (A6xx gen1) Low-Resolution Z (LRZ) layout and state machine.
//
// SPDX-License-Identifier: MIT
//
// Mirrors Mesa Turnip (tu_lrz.cc / tu_image.cc) and Gallium freedreno (fd6_gmem.cc / fd6_emit.cc)
// for Adreno 640 (SM8150):
//   - LRZ tile dimensions per MSAA sample count: 8x8 (1x), 8x4 (2x), 4x4 (4x), 4x2 (8x).
//   - 16-bit depth bound per tile, pitch aligned to 256 bytes (GRAS_LRZ_BUFFER_PITCH scale >> 5),
//     height aligned to 16 tiles, array pitch aligned to 256 bytes (scale >> 8).
//   - 512-byte fast-clear buffer (256-byte aligned), valid for LRZ images up to 256 KiB when
//     cleared to 1.0 (LESS/LEQUAL) or 0.0 (GREATER/GEQUAL) via hardware LRZ_CLEAR (event 37).
//   - Per-pass direction tracking (Unknown -> Less | Greater -> Invalid on direction flip or
//     non-monotonic depth write), read-only LRZ testing on discard/alpha-test (EARLY_LRZ_LATE_Z),
//     and safe disablement when stencil writes or occlusion queries are active.
#pragma once

#include <cstdint>
#include <cstdlib>

#include "hakios-metal/a6xx.hpp"

namespace hakios::metal::render {

constexpr uint32_t kLrzFastClearBytes = 512u;
constexpr uint32_t kLrzFastClearMaxBufferBytes = 256u * 1024u;
constexpr uint32_t kLrzPitchAlignBytes = 256u;
constexpr uint32_t kLrzHeightAlignTiles = 16u;
constexpr uint32_t kLrzMaxPitchBytes = a6xx::A6XX_GRAS_LRZ_BUFFER_PITCH_PITCH__MASK << a6xx::A6XX_GRAS_LRZ_BUFFER_PITCH_PITCH__SCALE;
constexpr uint64_t kLrzMaxArrayPitchBytes =
    uint64_t(a6xx::A6XX_GRAS_LRZ_BUFFER_PITCH_ARRAY_PITCH__MASK >> a6xx::A6XX_GRAS_LRZ_BUFFER_PITCH_ARRAY_PITCH__SHIFT)
    << a6xx::A6XX_GRAS_LRZ_BUFFER_PITCH_ARRAY_PITCH__SCALE;

struct LrzLayout {
    uint32_t blockW = 0;
    uint32_t blockH = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t alignedHeight = 0;
    uint32_t pitchBytes = 0;
    uint32_t arrayPitchBytes = 0;
    uint32_t fastClearBytes = 0;
    uint64_t fastClearOffset = 0;
    uint64_t totalBytes = 0;
    bool valid = false;
    bool fastClearOk = false;
};

enum class LrzDirection : uint8_t {
    kUnknown = 0,
    kLess = 1,
    kGreater = 2,
    kInvalid = 3,
};

struct LrzPassState {
    bool valid = false;
    bool fastClearEnabled = false;
    LrzDirection dir = LrzDirection::kUnknown;
    double clearDepth = 1.0;
    uint64_t bufferBase = 0;
    uint32_t bufferPitch = 0;
    uint32_t bufferArrayPitch = 0;
    uint64_t fastClearBase = 0;
};

struct LrzDrawInput {
    bool hasDepth = false;
    bool depthTest = false;
    bool depthWrite = false;
    uint32_t depthCompare = a6xx::FUNC_ALWAYS;
    bool fsHasKill = false;
    bool fsWritesDepth = false;
    bool fsWritesSampleMask = false;
    bool fsReadsFb = false;
    bool stencilEnabled = false;
    bool stencilWrites = false;
    bool hasVisibilityQuery = false;
    bool fsHasSideEffects = false;
};

struct LrzDrawResult {
    uint32_t grasLrzCntl = 0;
    uint32_t rbLrzCntl = 0;
    bool enabled = false;
    bool writeEnabled = false;
    bool invalidated = false;
};

inline bool lrzRuntimeEnabled() {
    static const bool enabled = []() {
        const char* env = std::getenv("HACKIOS_LRZ");
        if (env != nullptr && env[0] == '0' && env[1] == '\0') {
            return false;
        }
        return true;
    }();
    return enabled;
}

inline LrzLayout computeLrzLayout(uint32_t width, uint32_t height, uint32_t samples) {
    LrzLayout out{};
    if (width == 0 || height == 0) {
        return out;
    }
    switch (samples) {
    case 1:
        out.blockW = 8;
        out.blockH = 8;
        break;
    case 2:
        out.blockW = 8;
        out.blockH = 4;
        break;
    case 4:
        out.blockW = 4;
        out.blockH = 4;
        break;
    case 8:
        out.blockW = 4;
        out.blockH = 2;
        break;
    default:
        return out;
    }
    const uint64_t tilesW = (uint64_t(width) + out.blockW - 1u) / out.blockW;
    const uint64_t tilesH = (uint64_t(height) + out.blockH - 1u) / out.blockH;
    const uint64_t pitchBytes = ((tilesW * 2u) + kLrzPitchAlignBytes - 1u) & ~uint64_t(kLrzPitchAlignBytes - 1u);
    const uint64_t alignedH = (tilesH + kLrzHeightAlignTiles - 1u) & ~uint64_t(kLrzHeightAlignTiles - 1u);
    const uint64_t arrayPitch = ((pitchBytes * alignedH) + 255u) & ~uint64_t(255u);
    if (pitchBytes == 0 || pitchBytes > kLrzMaxPitchBytes || arrayPitch == 0 || arrayPitch > kLrzMaxArrayPitchBytes) {
        return out;
    }
    out.width = uint32_t(tilesW);
    out.height = uint32_t(tilesH);
    out.alignedHeight = uint32_t(alignedH);
    out.pitchBytes = uint32_t(pitchBytes);
    out.arrayPitchBytes = uint32_t(arrayPitch);
    out.fastClearOk = arrayPitch <= kLrzFastClearMaxBufferBytes;
    out.fastClearOffset = arrayPitch;
    out.fastClearBytes = out.fastClearOk ? kLrzFastClearBytes : 0u;
    out.totalBytes = (out.fastClearOffset + out.fastClearBytes + 4095u) & ~uint64_t(4095u);
    out.valid = true;
    return out;
}

inline uint32_t lrzBufferPitchWord(uint32_t pitchBytes, uint32_t arrayPitchBytes) {
    return a6xx::A6XX_GRAS_LRZ_BUFFER_PITCH_PITCH(pitchBytes) |
           a6xx::A6XX_GRAS_LRZ_BUFFER_PITCH_ARRAY_PITCH(arrayPitchBytes);
}

inline LrzPassState beginLrzPass(const LrzLayout& layout, uint64_t lrzGpuAddr, bool depthCleared, double clearDepth) {
    LrzPassState s{};
    if (!layout.valid || lrzGpuAddr == 0 || !depthCleared || !layout.fastClearOk) {
        return s;
    }
    if (clearDepth != 0.0 && clearDepth != 1.0) {
        return s;
    }
    s.valid = true;
    s.fastClearEnabled = true;
    s.dir = LrzDirection::kUnknown;
    s.clearDepth = clearDepth;
    s.bufferBase = lrzGpuAddr;
    s.bufferPitch = layout.pitchBytes;
    s.bufferArrayPitch = layout.arrayPitchBytes;
    s.fastClearBase = lrzGpuAddr + layout.fastClearOffset;
    return s;
}

inline LrzDrawResult evaluateLrzDraw(LrzPassState& state, const LrzDrawInput& in) {
    using namespace a6xx;
    LrzDrawResult res{};
    if (!state.valid || !in.hasDepth) {
        return res;
    }

    auto invalidate = [&]() {
        state.valid = false;
        state.dir = LrzDirection::kInvalid;
        res.invalidated = true;
    };

    // Fragment shader overriding depth: cannot early-test LRZ; if it also writes depth, invalidate.
    if (in.fsWritesDepth) {
        if (in.depthTest && in.depthWrite) {
            invalidate();
        }
        return res;
    }

    if (!in.depthTest) {
        if (in.depthWrite) {
            invalidate();
        }
        return res;
    }

    // Classify the depth compare function.
    LrzDirection drawDir = LrzDirection::kUnknown;
    bool isEqual = false;
    switch (in.depthCompare) {
    case FUNC_LESS:
    case FUNC_LEQUAL:
        drawDir = LrzDirection::kLess;
        break;
    case FUNC_GREATER:
    case FUNC_GEQUAL:
        drawDir = LrzDirection::kGreater;
        break;
    case FUNC_EQUAL:
        isEqual = true;
        break;
    case FUNC_NEVER:
        // Never passes depth; LRZ disabled for this draw, existing LRZ contents remain valid.
        return res;
    case FUNC_NOTEQUAL:
    case FUNC_ALWAYS:
    default:
        // Non-monotonic depth write can move depth farther than LRZ bound.
        if (in.depthWrite) {
            invalidate();
        }
        return res;
    }

    if (drawDir != LrzDirection::kUnknown) {
        if (state.fastClearEnabled) {
            const LrzDirection expected = (state.clearDepth == 0.0) ? LrzDirection::kGreater : LrzDirection::kLess;
            if (drawDir != expected) {
                invalidate();
                return res;
            }
        }
        if (state.dir == LrzDirection::kUnknown) {
            state.dir = drawDir;
        } else if (state.dir != drawDir) {
            invalidate();
            return res;
        }
    } else if (isEqual) {
        // EQUAL can read-test an established LRZ direction, but cannot establish direction or write LRZ.
        if (state.dir == LrzDirection::kUnknown) {
            return res;
        }
    }

    // Stencil writes (zfail/sfail side effects) or visibility occlusion queries must not be early-culled by LRZ.
    if (in.stencilWrites || in.hasVisibilityQuery) {
        return res;
    }

    const bool canWrite = in.depthWrite && !isEqual &&
                          !in.fsHasKill && !in.fsWritesSampleMask && !in.fsReadsFb &&
                          !in.stencilEnabled && !in.fsHasSideEffects;

    uint32_t gras = A6XX_GRAS_LRZ_CNTL_ENABLE | A6XX_GRAS_LRZ_CNTL_Z_TEST_ENABLE;
    if (canWrite) {
        gras |= A6XX_GRAS_LRZ_CNTL_LRZ_WRITE;
    }
    if (state.dir == LrzDirection::kGreater) {
        gras |= A6XX_GRAS_LRZ_CNTL_GREATER;
    }
    if (state.fastClearEnabled) {
        gras |= A6XX_GRAS_LRZ_CNTL_FC_ENABLE;
    }

    res.grasLrzCntl = gras;
    res.rbLrzCntl = A6XX_RB_LRZ_CNTL_ENABLE;
    res.enabled = true;
    res.writeEnabled = canWrite;
    return res;
}

}  // namespace hakios::metal::render
