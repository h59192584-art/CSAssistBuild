//qq298291661 开源

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

// 定义高精度浮点位移
struct FloatMove {
    double dx = 0.0;
    double dy = 0.0;
};

// 定义发给硬件的整数位移
struct IntMove {
    int dx = 0;
    int dy = 0;
};

/**
 * @brief 亚像素级高精度子帧累加器
 *
 * 原理：将 double 类型的小数位移，通过 Q16 定点数（放大 65536 倍）暂存。
 * 每次 consume 时，提取整数部分发给鼠标硬件，小数部分留在内部作为残差。
 * 彻底解决 0.4px 连续输出却永远发不出去（被截断为 0）的精度丢失问题。
 */
class SubFrameAccumulator {
public:
    explicit SubFrameAccumulator(int max_step_limit = 0)
        : max_step_(max_step_limit) {}

    /**
     * @brief 输入高精度位移，返回硬件可执行的整数位移
     */
    IntMove consume(FloatMove move) {
        // 1. 数据防呆：遇到 NaN 或无限大直接清空，防止鼠标飞天
        if (!std::isfinite(move.dx) || !std::isfinite(move.dy)) {
            reset();
            return {};
        }

        // 2. 将输入的浮点位移转化为 Q16 定点数，并累加到历史残差中
        residual_x_ = saturatingAdd(residual_x_, toQ16(move.dx));
        residual_y_ = saturatingAdd(residual_y_, toQ16(move.dy));

        // 3. 提取整数部分（这就是这次要真正发给鼠标的值）
        IntMove out;
        out.dx = quantizeQ16(residual_x_);
        out.dy = quantizeQ16(residual_y_);

        // 4. 把已经发出去的整数部分从残差里扣除
        residual_x_ = saturatingSub(residual_x_, fromInt(out.dx));
        residual_y_ = saturatingSub(residual_y_, fromInt(out.dy));

        return out;
    }

    // 重置残差（比如切换目标、丢帧或系统卡顿时调用）
    void reset() {
        residual_x_ = 0;
        residual_y_ = 0;
    }

    // 获取当前尚未发出的残差（用于调试或监控）
    FloatMove getResidual() const {
        return { toDouble(residual_x_), toDouble(residual_y_) };
    }

    // 动态设置单次发送的最大限幅（防止外挂毛刺）
    void setMaxStep(int max_step) {
        max_step_ = max_step;
    }

private:
    // 使用 16 位小数精度（Q16）。1 相当于 65536。
    static constexpr int kFractionBits = 16;
    static constexpr std::int64_t kOne = 1LL << kFractionBits;
    static constexpr std::int64_t kHalf = kOne >> 1;

    // double 转 Q16 定点数
    static std::int64_t toQ16(double value) {
        const double scaled = value * static_cast<double>(kOne);
        if (scaled >= static_cast<double>(std::numeric_limits<std::int64_t>::max()))
            return std::numeric_limits<std::int64_t>::max();
        if (scaled <= static_cast<double>(std::numeric_limits<std::int64_t>::min()))
            return std::numeric_limits<std::int64_t>::min();
        return static_cast<std::int64_t>(std::llround(scaled));
    }

    // 整数转 Q16 定点数
    static std::int64_t fromInt(int value) {
        return static_cast<std::int64_t>(value) * kOne;
    }

    // Q16 定点数转 double（用于调试）
    static double toDouble(std::int64_t value) {
        return static_cast<double>(value) / static_cast<double>(kOne);
    }

    // 四舍五入并提取整数部分
    int quantizeQ16(std::int64_t value) const {
        std::int64_t rounded = value / kOne;
        const std::int64_t remainder = value % kOne;
        if (remainder >= kHalf) ++rounded;
        else if (remainder <= -kHalf) --rounded;

        // 单次发送限幅（商业保险）
        if (max_step_ > 0) {
            rounded = std::clamp(rounded,
                static_cast<std::int64_t>(-max_step_),
                static_cast<std::int64_t>(max_step_));
        }

        // 终极防溢出，确保能安全转换为 int
        if (rounded > std::numeric_limits<int>::max()) return std::numeric_limits<int>::max();
        if (rounded < std::numeric_limits<int>::min()) return std::numeric_limits<int>::min();

        return static_cast<int>(rounded);
    }

    // 饱和加法，防溢出
    static std::int64_t saturatingAdd(std::int64_t a, std::int64_t b) {
        if (b > 0 && a > std::numeric_limits<std::int64_t>::max() - b)
            return std::numeric_limits<std::int64_t>::max();
        if (b < 0 && a < std::numeric_limits<std::int64_t>::min() - b)
            return std::numeric_limits<std::int64_t>::min();
        return a + b;
    }

    // 饱和减法，防溢出
    static std::int64_t saturatingSub(std::int64_t a, std::int64_t b) {
        if (b == std::numeric_limits<std::int64_t>::min())
            return a >= 0 ? std::numeric_limits<std::int64_t>::max() : a - b;
        return saturatingAdd(a, -b);
    }

    std::int64_t residual_x_ = 0;
    std::int64_t residual_y_ = 0;
    int max_step_ = 0; // 0 表示不限制
};
