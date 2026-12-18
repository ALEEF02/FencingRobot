#include "adapters/motion/SimulatedMotionAdapter.hpp"

#include <cmath>
#include <algorithm>

namespace fencing::adapters {
std::optional<std::string> SimulatedMotionAdapter::checkTiming(const std::vector<domain::MotionPlan>& plans) {
    for (std::size_t i = 0; i < plans.size(); ++i) {
        const double duration = plans[i].requested_duration_seconds;
        if (!std::isfinite(duration) || duration <= 0)
            return "Motion step " + std::to_string(i + 1) + " needs a finite positive duration";
    }
    origin_m_ = position_m_;
    return std::string{};
}

bool SimulatedMotionAdapter::commandManualAxialMovement(double distance_m) {
    if (manual_.feedback.state == domain::ExecutionState::Running ||
        !std::isfinite(distance_m) || distance_m == 0) return false;
    constexpr double speed_mps = 0.1;
    manual_ = {std::abs(distance_m) / speed_mps, {domain::ExecutionState::Running, {}}, now_(),
               {}, std::copysign(speed_mps, distance_m), position_m_};
    return true;
}

bool SimulatedMotionAdapter::returnToOrigin() {
    if (std::abs(origin_m_ - position_m_) > 1e-9)
        return commandManualAxialMovement(origin_m_ - position_m_);
    manual_.feedback = {domain::ExecutionState::Succeeded, 0.0};
    return true;
}

bool SimulatedMotionAdapter::start(const domain::MotionPlan& plan) {
    if (motion_.feedback.state == domain::ExecutionState::Running || paused_) return false;
    if (!std::isfinite(plan.requested_duration_seconds) || plan.requested_duration_seconds <= 0) return false;
    motion_.duration_seconds = plan.requested_duration_seconds;
    started_.push_back(plan.blade_movement.id);
    motion_.feedback = {domain::ExecutionState::Running, {}};
    motion_.began = now_();
    motion_.elapsed_before_pause = {};
    return true;
}

bool SimulatedMotionAdapter::start(const domain::PositioningStep& step) {
    if (positioning_.feedback.state == domain::ExecutionState::Running || paused_) return false;
    if (!std::isfinite(step.duration_seconds) || step.duration_seconds <= 0) return false;
    positioning_.duration_seconds = step.duration_seconds;
    positioning_.speed_mps = step.speed_mps;
    positioning_.start_m = position_m_;
    positioning_.feedback = {domain::ExecutionState::Running, {}};
    positioning_.began = now_();
    positioning_.elapsed_before_pause = {};
    return true;
}

domain::ExecutionFeedback SimulatedMotionAdapter::poll(Channel& channel) {
    if (channel.feedback.state == domain::ExecutionState::Running) {
        auto active_time = channel.elapsed_before_pause;
        if (!paused_) active_time += now_() - channel.began;
        const double seconds = std::chrono::duration<double>(active_time).count();
        if (channel.speed_mps != 0)
            position_m_ = channel.start_m + channel.speed_mps * std::min(seconds, channel.duration_seconds);
        if (seconds >= channel.duration_seconds)
            channel.feedback = {domain::ExecutionState::Succeeded, seconds};
    }
    return channel.feedback;
}

domain::ExecutionFeedback SimulatedMotionAdapter::pollMotionFeedback() { return poll(motion_); }
domain::ExecutionFeedback SimulatedMotionAdapter::pollPositioningFeedback() { return poll(positioning_); }

bool SimulatedMotionAdapter::pause() {
    const bool anything_running = motion_.feedback.state == domain::ExecutionState::Running ||
                                  positioning_.feedback.state == domain::ExecutionState::Running;
    if (!anything_running || paused_) return false;
    const auto now = now_();
    if (motion_.feedback.state == domain::ExecutionState::Running)
        motion_.elapsed_before_pause += now - motion_.began;
    if (positioning_.feedback.state == domain::ExecutionState::Running)
        positioning_.elapsed_before_pause += now - positioning_.began;
    paused_ = true;
    return true;
}
bool SimulatedMotionAdapter::resume() {
    const bool anything_running = motion_.feedback.state == domain::ExecutionState::Running ||
                                  positioning_.feedback.state == domain::ExecutionState::Running;
    if (!anything_running || !paused_) return false;
    const auto now = now_();
    if (motion_.feedback.state == domain::ExecutionState::Running) motion_.began = now;
    if (positioning_.feedback.state == domain::ExecutionState::Running) positioning_.began = now;
    paused_ = false;
    return true;
}
bool SimulatedMotionAdapter::cancel() {
    // Include partial travel since the last tick, even when reset interrupts a pause.
    poll(positioning_);
    poll(manual_);
    paused_ = false;
    motion_.feedback = {};
    positioning_.feedback = {};
    manual_.feedback = {};
    return true;
}
} // namespace fencing::adapters
