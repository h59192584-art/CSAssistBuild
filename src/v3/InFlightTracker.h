//qq 298291661 开源

#pragma once

#include <cstdint>
#include <cmath>
#include <algorithm>
#include <mutex>

/**
 * @brief 飞航位移追踪器 (史密斯预估核心组件)
 *
 * 核心逻辑：
 * 在存在 50~60ms 画面延迟的系统中，你刚刚发出的鼠标指令，需要过一段时间才能体现在画面上。
 * 这个追踪器记录了你最近发出的位移，并能随时提取出“已发出但未生效”的位移总量。
 * 控制器用“画面误差”减去这个总量，才能得到真实的物理剩余距离，从而进行精准的物理刹车。
 */
class InFlightTracker {
public:
    // 环形队列容量，1024 在 1000Hz 下足够存储 1 秒以上的高频微步历史数据
    static constexpr size_t kCapacity = 1024;

    void Reset() {
        std::lock_guard<std::mutex> lock(tracker_mutex_);
        head_ = 0;
        count_ = 0;
    }

    /**
     * @brief 记录一次鼠标位移指令
     * @param now_us 发出该指令时的系统微秒级时间戳
     * @param dx X轴（水平）位移
     * @param dy Y轴（垂直）位移
     */
    void PushMove(uint64_t now_us, double dx, double dy = 0.0) {
        // 如果位移为 0，无需记录，节省性能
        if (!std::isfinite(dx) || !std::isfinite(dy)) return;
        if (std::abs(dx) < 0.001 && std::abs(dy) < 0.001) return;

        std::lock_guard<std::mutex> lock(tracker_mutex_);
        records_[head_] = { now_us, dx, dy };
        head_ = (head_ + 1) % kCapacity;
        if (count_ < kCapacity) count_++;
    }

    /**
     * @brief 获取指定延迟窗口内的 X 轴在途位移总和
     * @param now_us 控制器处理帧的主机时间 (微秒)
     * @param latency_sec 测出的系统总延迟 (秒，例如 0.05)
     * @return 尚未在画面上生效的 X 轴位移总和
     */
    double GetInFlightDx(uint64_t now_us, double latency_sec) const {
        return GetUnseenDx(now_us, WindowUs(latency_sec));
    }

    double GetUnseenDx(uint64_t captured_us, uint64_t write_to_capture_us) const {
        std::lock_guard<std::mutex> lock(tracker_mutex_);

        double sum = 0.0;
        // 从最新的记录开始向过去回溯
        for (size_t i = 0; i < count_; ++i) {
            // 环形队列的逆序遍历：最新的是 head_-1，最老的是 head-count_
            size_t idx = (head_ + kCapacity - 1 - i) % kCapacity;

            const uint64_t stamp = records_[idx].time_us;
            if (stamp <= captured_us && captured_us - stamp >= write_to_capture_us) continue;

            // 物理严格 100% 统计在途未生效位移，杜绝高延迟下尾部打折漏算引发的过冲与自激震荡
            sum += records_[idx].dx;
        }
        return sum;
    }

    /**
     * @brief 获取指定延迟窗口内的 Y 轴在途位移总和
     */
    double GetInFlightDy(uint64_t now_us, double latency_sec) const {
        std::lock_guard<std::mutex> lock(tracker_mutex_);
        const uint64_t latency_us = WindowUs(latency_sec);

        double sum = 0.0;
        for (size_t i = 0; i < count_; ++i) {
            size_t idx = (head_ + kCapacity - 1 - i) % kCapacity;
            const uint64_t stamp = records_[idx].time_us;
            if (stamp <= now_us && now_us - stamp >= latency_us) continue;
            sum += records_[idx].dy;
        }
        return sum;
    }

    /**
     * @brief 获取综合在途距离（幅值），用于物理刹车拦截
     */
    double GetInFlightMagnitude(uint64_t now_us, double latency_sec) const {
        std::lock_guard<std::mutex> lock(tracker_mutex_);
        const uint64_t latency_us = WindowUs(latency_sec);
        double dx = 0.0, dy = 0.0;
        for (size_t i = 0; i < count_; ++i) {
            const size_t idx = (head_ + kCapacity - 1 - i) % kCapacity;
            const auto& rec = records_[idx];
            if (rec.time_us <= now_us && now_us - rec.time_us >= latency_us) continue;
            dx += rec.dx; dy += rec.dy;
        }
        return std::hypot(dx, dy);
    }

private:
    static uint64_t WindowUs(double sec) {
        if (!std::isfinite(sec) || sec <= 1e-6) sec = 0.001;
        // The public controller accepts at most 200 ms. Cap invalid external values
        // at a representable interval without a floating-to-integer overflow.
        return static_cast<uint64_t>((std::min)(sec, 3600.0) * 1000000.0);
    }
    struct Record {
        uint64_t time_us = 0;
        double dx = 0.0;
        double dy = 0.0;
    };

    mutable std::mutex tracker_mutex_;
    Record records_[kCapacity];
    size_t head_ = 0;
    size_t count_ = 0;
};
