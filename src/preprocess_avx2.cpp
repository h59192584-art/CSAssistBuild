#include "preprocess.h"
#include <immintrin.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>

void preprocessBgraToNchwAvx2(
    const uint8_t* bgra, int width,
    int inputSize, const int* xMap, const int* yMap, float* output,
    float& meanValue, float& maxValue) noexcept {
    if(inputSize<=0||(inputSize%8)!=0)return;
    const size_t plane = static_cast<size_t>(inputSize) * inputSize;
    const __m256 scale = _mm256_set1_ps(1.0f / 255.0f);
    const __m256i channelMask = _mm256_set1_epi32(255);
    bool identity=width==inputSize;
    for(int x=0;identity&&x<inputSize;++x)identity=xMap[x]==x;
    __m256i sumVector = _mm256_setzero_si256();
    __m256 maxVector = _mm256_setzero_ps();

    for (int y = 0; y < inputSize; ++y) {
        const uint8_t* rowBytes = bgra +
            static_cast<size_t>(yMap[y]) * static_cast<size_t>(width) * 4;
        const int* rowPixels = reinterpret_cast<const int*>(rowBytes);
        const size_t dstRow = static_cast<size_t>(y) * inputSize;

        for (int x = 0; x < inputSize; x += 8) {
            const __m256i packed = identity
                ? _mm256_loadu_si256(reinterpret_cast<const __m256i*>(rowPixels+x))
                : _mm256_i32gather_epi32(rowPixels,_mm256_loadu_si256(reinterpret_cast<const __m256i*>(xMap+x)),4);

            const __m256i blueI = _mm256_and_si256(packed, channelMask);
            const __m256i greenI = _mm256_and_si256(
                _mm256_srli_epi32(packed, 8), channelMask);
            const __m256i redI = _mm256_and_si256(
                _mm256_srli_epi32(packed, 16), channelMask);

            const __m256 red = _mm256_mul_ps(_mm256_cvtepi32_ps(redI), scale);
            const __m256 green = _mm256_mul_ps(_mm256_cvtepi32_ps(greenI), scale);
            const __m256 blue = _mm256_mul_ps(_mm256_cvtepi32_ps(blueI), scale);

            const size_t dst = dstRow + static_cast<size_t>(x);
            _mm256_storeu_ps(output + dst, red);
            _mm256_storeu_ps(output + plane + dst, green);
            _mm256_storeu_ps(output + plane * 2 + dst, blue);

            const __m256i pixelSum = _mm256_add_epi32(_mm256_add_epi32(redI,greenI),blueI);
            sumVector = _mm256_add_epi32(sumVector,pixelSum);
            maxVector = _mm256_max_ps(
                maxVector, _mm256_max_ps(red, _mm256_max_ps(green, blue)));
        }
    }

    alignas(32) int32_t sums[8];
    alignas(32) float maxima[8];
    _mm256_store_si256(reinterpret_cast<__m256i*>(sums),sumVector);
    _mm256_store_ps(maxima, maxVector);

    double total = 0.0;
    float maximum = 0.0f;
    for (int i = 0; i < 8; ++i) {
        total += sums[i];
        maximum = (std::max)(maximum, maxima[i]);
    }
    meanValue = static_cast<float>(total / (static_cast<double>(plane) * 3.0 * 255.0));
    maxValue = maximum;
}