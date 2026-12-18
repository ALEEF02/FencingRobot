#pragma once
#include "core/ports/driven/ForExecutingRobotMotion.hpp"
#include <chrono>
#include <functional>
#include <utility>
#include <string>
#include <vector>

namespace fencing::adapters {
// DEMO/TEST ONLY. No GPIO, actuator, ROS 2, or LeRobot interaction.
class SimulatedMotionAdapter final : public ports::driven::ForExecutingRobotMotion {
public:
    using Clock = std::chrono::steady_clock;
    explicit SimulatedMotionAdapter(std::function<Clock::time_point()> now = Clock::now)
        : now_(std::move(now)) {}
    std::optional<std::string> checkTiming(const std::vector<domain::MotionPlan>& plans) override;
    std::optional<std::string> pollTimingCheck() override { return std::string{}; }
    bool start(const domain::MotionPlan& plan) override;
    bool start(const domain::PositioningStep& step) override;
    domain::ExecutionFeedback pollMotionFeedback() override;
    domain::ExecutionFeedback pollPositioningFeedback() override;
    bool pause() override;
    bool resume() override;
    bool cancel() override;
    bool commandManualAxialMovement(double distance_m) override;
    bool returnToOrigin() override;
    double axialPosition() const { return position_m_; }
    domain::ExecutionFeedback pollManualFeedback() override { return poll(manual_); }
    bool commandManualRotation(double) override { return true; }
    const std::vector<std::string>& startedMovements() const { return started_; }
private:
    struct Channel {
        double duration_seconds{};
        domain::ExecutionFeedback feedback;
        std::chrono::steady_clock::time_point began{};
        std::chrono::steady_clock::duration elapsed_before_pause{};
        double speed_mps{};
        double start_m{};
    };

    domain::ExecutionFeedback poll(Channel& channel);

    std::function<Clock::time_point()> now_;
    Channel motion_;
    Channel positioning_;
    Channel manual_;
    bool paused_{false};
    double position_m_{};
    double origin_m_{};
    std::vector<std::string> started_;
};
} // namespace fencing::adapters
