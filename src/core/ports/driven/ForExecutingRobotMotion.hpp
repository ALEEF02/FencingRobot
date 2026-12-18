#pragma once
#include "core/domain/Types.hpp"

namespace fencing::ports::driven {
class ForExecutingRobotMotion {
public:
    virtual ~ForExecutingRobotMotion() = default;
    // Successful preflight captures the run's axial origin. Pending checks are cancellable.
    // No value while pending, empty string on success, otherwise a rejection reason.
    virtual std::optional<std::string> checkTiming(const std::vector<domain::MotionPlan>& plans) = 0;
    virtual std::optional<std::string> pollTimingCheck() = 0;
    // Nonblocking start. poll() reports progression; implementation owns timing.
    virtual bool start(const domain::MotionPlan& plan) = 0;
    virtual bool start(const domain::PositioningStep& step) = 0;
    // Immediate dispatch errors only. Asynchronous failures travel with their lane feedback.
    virtual std::string lastError() const { return {}; }
    virtual domain::ExecutionFeedback pollMotionFeedback() = 0;
    virtual domain::ExecutionFeedback pollPositioningFeedback() = 0;
    virtual domain::ExecutionFeedback pollManualFeedback() = 0;
    domain::ExecutionState pollMotion() { return pollMotionFeedback().state; }
    domain::ExecutionState pollPositioning() { return pollPositioningFeedback().state; }
    // These are each for both Motion and Positioning simultaneously
    virtual bool pause() = 0;
    virtual bool resume() = 0;
    virtual bool cancel() = 0;
    virtual bool commandManualAxialMovement(double distance_m) = 0;
    // Use the manual channel to return to the origin of the last successful preflight.
    virtual bool returnToOrigin() = 0;
    virtual bool commandManualRotation(double degrees) = 0;
};
} // namespace fencing::ports::driven
