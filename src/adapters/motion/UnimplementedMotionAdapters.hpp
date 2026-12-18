#pragma once
#include "core/ports/driven/ForExecutingRobotMotion.hpp"

namespace fencing::adapters {
// TODO: implement ROS 2 adapter (rclcpp actions/services/controllers).
// Keep ROS 2 headers/messages out of src/core entirely.
class ROS2MotionAdapter final : public ports::driven::ForExecutingRobotMotion {
public:
    std::optional<std::string> checkTiming(const std::vector<domain::MotionPlan>&) override {
        return "The ROS 2 backend does not support scheduled playback yet";
    }
    std::optional<std::string> pollTimingCheck() override { return "ROS 2 backend unavailable"; }
    domain::ExecutionFeedback pollManualFeedback() override { return {domain::ExecutionState::Failed, {}}; }
    bool start(const domain::MotionPlan&) override { return false; }
    bool start(const domain::PositioningStep&) override { return false; }
    domain::ExecutionFeedback pollMotionFeedback() override { return {domain::ExecutionState::Failed, {}}; }
    domain::ExecutionFeedback pollPositioningFeedback() override { return {domain::ExecutionState::Failed, {}}; }
    bool pause() override { return false; }
    bool resume() override { return false; }
    bool cancel() override { return false; }
    bool commandManualAxialMovement(double) override { return false; }
    bool returnToOrigin() override { return false; }
    bool commandManualRotation(double) override { return false; }
};
} // namespace fencing::adapters
