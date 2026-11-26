#pragma once
#include <cstdint>

bool preprocessAvx2Available() noexcept;
const char* preprocessBackendName() noexcept;

void preprocessBgraToNchw(
    const uint8_t* bgra,
    int width,
    int height,
    int inputSize,
    const int* xMap,
    const int* yMap,
    float* output,
    float& meanValue,
    float& maxValue) noexcept;

void preprocessBgraToNchwScalar(
    const uint8_t* bgra,
    int width,
    int inputSize,
    const int* xMap,
    const int* yMap,
    float* output,
    float& meanValue,
    float& maxValue) noexcept;

void preprocessBgraToNchwAvx2(
    const uint8_t* bgra,
    int width,
    int inputSize,
    const int* xMap,
    const int* yMap,
    float* output,
    float& meanValue,
    float& maxValue) noexcept;