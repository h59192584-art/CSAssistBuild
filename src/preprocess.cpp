#include "preprocess.h"
#ifdef _WIN32
#include <windows.h>
#endif
#include <algorithm>
#include <cstddef>
#include <cstdint>

#ifndef PF_AVX2_INSTRUCTIONS_AVAILABLE
#define PF_AVX2_INSTRUCTIONS_AVAILABLE 40
#endif

bool preprocessAvx2Available() noexcept {
#if defined(_WIN32)
    static const bool available=IsProcessorFeaturePresent(PF_AVX2_INSTRUCTIONS_AVAILABLE)!=FALSE;
#elif (defined(__x86_64__) || defined(__i386__)) && defined(__GNUC__)
    static const bool available=__builtin_cpu_supports("avx2")!=0;
#else
    static const bool available=false;
#endif
    return available;
}

const char* preprocessBackendName() noexcept {
    return preprocessAvx2Available() ? "AVX2 direct/gather" : "Scalar fallback";
}

void preprocessBgraToNchw(
    const uint8_t* bgra, int width, int /*height*/,
    int inputSize, const int* xMap, const int* yMap, float* output,
    float& meanValue, float& maxValue) noexcept {
    if (inputSize>0 && inputSize%8==0 && preprocessAvx2Available()) {
        preprocessBgraToNchwAvx2(
            bgra, width, inputSize, xMap, yMap, output, meanValue, maxValue);
    } else {
        preprocessBgraToNchwScalar(
            bgra, width, inputSize, xMap, yMap, output, meanValue, maxValue);
    }
}

void preprocessBgraToNchwScalar(
    const uint8_t* bgra, int width,
    int inputSize, const int* xMap, const int* yMap, float* output,
    float& meanValue, float& maxValue) noexcept {
    if(inputSize<=0)return;
    const size_t plane = static_cast<size_t>(inputSize) * inputSize;
    constexpr float scale = 1.0f / 255.0f;
    uint64_t sum = 0;
    uint8_t maximum = 0;

    for (int y = 0; y < inputSize; ++y) {
        const uint8_t* row = bgra +
            static_cast<size_t>(yMap[y]) * static_cast<size_t>(width) * 4;
        const size_t dstRow = static_cast<size_t>(y) * inputSize;
        for (int x = 0; x < inputSize; ++x) {
            const uint8_t* pixel = row + static_cast<size_t>(xMap[x]) * 4;
            const uint8_t b = pixel[0];
            const uint8_t g = pixel[1];
            const uint8_t r = pixel[2];
            const size_t dst = dstRow + static_cast<size_t>(x);
            output[dst] = static_cast<float>(r) * scale;
            output[plane + dst] = static_cast<float>(g) * scale;
            output[plane * 2 + dst] = static_cast<float>(b) * scale;
            sum += static_cast<uint64_t>(r) + g + b;
            maximum = (std::max)(maximum, (std::max)(r, (std::max)(g, b)));
        }
    }
    meanValue = static_cast<float>(
        static_cast<double>(sum) / (static_cast<double>(plane) * 3.0 * 255.0));
    maxValue = static_cast<float>(maximum) * scale;
}