#pragma once
#include "core/domain/Types.hpp"
#include "core/ports/driven/ForExecutingRobotMotion.hpp"
#include <functional>
#include <utility>
#include <chrono>
#include <cstddef>
#include <optional>
#include <vector>

namespace fencing::application {

// Internal application component. No Qt, ROS 2, LeRobot, or transport types.
class MotionOrchestrator {
public:
    using Clock = std::chrono::steady_clock;
    using Now = std::function<Clock::time_point()>;
    explicit MotionOrchestrator(ports::driven::ForExecutingRobotMotion& motion, Now now = Clock::now)
        : motion_(motion), now_(std::move(now)) {}

    bool start(const domain::Drill& drill, std::vector<domain::MotionPlan> plans);
    void tick();
    bool pause();
    bool resume();
    bool cancel();
    bool reset(const domain::MotionPlan& en_garde);
    void discardOrigin() { has_origin_ = false; }
    void latchEmergencyStop();
    domain::DrillState state() const { return state_; }
    const std::string& failureReason() const { return failure_reason_; }

    std::size_t runNumber() const { return run_number_; }
    std::vector<domain::TimingWarning> completedWarnings() const {
        return state_ == domain::DrillState::Completed ? warnings_ : std::vector<domain::TimingWarning>{};
    }

private:
    // Each timeline is its own small state machine. A motion may therefore be
    // Running at the same time as a positioning step.
    enum class StepState { Pending, Running, Completed };

    struct ScheduledMotion {
        domain::MotionStep timing;
        domain::MotionPlan plan;
        StepState state{StepState::Pending};
        double observed_start{};
        bool held_next_step{};
    };

    struct ScheduledPositioning {
        domain::PositioningStep step;
        StepState state{StepState::Pending};
        double observed_start{};
        bool held_next_step{};
    };

    void recordTiming(const char* lane, std::size_t index, const std::string& movement,
                      double scheduled, double duration, double started, double finished, bool held,
                      std::optional<double> backend_duration);
    void failDrill(std::string reason);
    void beginPlayback();
    void tickReset();
    double elapsedSeconds() const;
    void tickMotionTimeline(double elapsed_seconds);
    void tickPositioningTimeline(double elapsed_seconds);
    bool timelinesComplete() const;
    void clearSchedule();

    ports::driven::ForExecutingRobotMotion& motion_;
    Now now_;
    std::size_t run_number_{};
    bool returning_base_{false};
    bool has_origin_{false};
    std::string failure_reason_;
    std::vector<domain::TimingWarning> warnings_;
    std::vector<ScheduledMotion> motions_;
    std::vector<ScheduledPositioning> positionings_;
    std::optional<std::size_t> active_motion_index_;
    std::optional<std::size_t> active_positioning_index_;
    Clock::time_point last_resumed_at_{};
    Clock::duration elapsed_before_pause_{};
    domain::DrillState state_{domain::DrillState::Idle};
};
} // namespace fencing::application
