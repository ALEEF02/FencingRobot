#include "core/application/MotionOrchestrator.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <sstream>
#include <utility>

namespace fencing::application {
namespace {

std::string describeStep(std::size_t index, const domain::MotionStep& step) {
    std::ostringstream text;
    text << "Motion step " << index + 1 << " (" << step.movement_id << ", start "
         << step.start_time_seconds << " s, duration " << step.duration_seconds << " s)";
    return text.str();
}

std::string describeStep(std::size_t index, const domain::PositioningStep& step) {
    std::ostringstream text;
    text << "Positioning step " << index + 1 << " ("
         << (step.speed_mps > 0 ? "forward" : "backward") << " " << step.speed_mps
         << " m/s, start " << step.start_time_seconds << " s, duration " << step.duration_seconds << " s)";
    return text.str();
}

std::string stepFailure(const std::string& step, const std::string& stage, const std::string& detail) {
    return step + " " + stage + ": " + (detail.empty() ? "Backend supplied no further details" : detail);
}

} // namespace

bool MotionOrchestrator::start(
    const domain::Drill& drill, std::vector<domain::MotionPlan> plans) {
    if (state_ == domain::DrillState::Starting || state_ == domain::DrillState::Resetting ||
        state_ == domain::DrillState::Running || state_ == domain::DrillState::Paused ||
        state_ == domain::DrillState::EmergencyStopped || drill.motion_steps.empty() ||
        plans.size() != drill.motion_steps.size()) return false;

    failure_reason_.clear();
    const auto timing = motion_.checkTiming(plans);
    if (timing && !timing->empty()) {
        failure_reason_ = "Drill preflight failed: " + *timing;
        return false;
    }
    std::vector<ScheduledMotion> motions;
    motions.reserve(plans.size());
    for (std::size_t i = 0; i < plans.size(); ++i)
        motions.push_back({drill.motion_steps[i], std::move(plans[i])});
    // Keeping each timeline ordered makes finding the next due step simple.
    std::ranges::sort(motions, {}, [](const ScheduledMotion& scheduled) {
        return scheduled.timing.start_time_seconds;
    });

    std::vector<ScheduledPositioning> positionings;
    positionings.reserve(drill.positioning_steps.size());
    for (const auto& step : drill.positioning_steps) {
        positionings.push_back({.step = step});
    }
    std::ranges::sort(positionings, {}, [](const ScheduledPositioning& scheduled) {
        return scheduled.step.start_time_seconds;
    });

    warnings_.clear();
    motions_ = std::move(motions);
    positionings_ = std::move(positionings);
    active_motion_index_.reset();
    active_positioning_index_.reset();
    elapsed_before_pause_ = Clock::duration::zero();
    if (!timing) {
        state_ = domain::DrillState::Starting;
        return true;
    }
    beginPlayback();

    // This also starts any steps whose start time is zero.
    tick();
    return state_ == domain::DrillState::Running ||
           state_ == domain::DrillState::Completed;
}

void MotionOrchestrator::beginPlayback() {
    ++run_number_;
    has_origin_ = true;
    last_resumed_at_ = now_();
    state_ = domain::DrillState::Running;
}

double MotionOrchestrator::elapsedSeconds() const {
    auto elapsed = elapsed_before_pause_;
    if (state_ == domain::DrillState::Running) {
        elapsed += now_() - last_resumed_at_;
    }
    return std::chrono::duration<double>(elapsed).count();
}

void MotionOrchestrator::tickMotionTimeline(double elapsed_seconds) {
    // First update the motion that is already running, if there is one.
    if (active_motion_index_) {
        auto& active = motions_[*active_motion_index_];
        const auto feedback = motion_.pollMotionFeedback();
        switch (feedback.state) {
            case domain::ExecutionState::Succeeded:
                recordTiming("Motion", *active_motion_index_, active.timing.movement_id,
                             active.timing.start_time_seconds, active.timing.duration_seconds,
                             active.observed_start, elapsed_seconds, active.held_next_step, feedback.elapsed_seconds);
                active.state = StepState::Completed;
                active_motion_index_.reset();
                break;
            case domain::ExecutionState::Failed:
                failDrill(stepFailure(describeStep(*active_motion_index_, active.timing),
                                      "failed", feedback.error));
                return;
            case domain::ExecutionState::Idle:
                // Ignore an unexpected Idle result for now. The scheduled
                // motion remains active and will be polled again next tick.
                break;
            case domain::ExecutionState::Running:
                // duration_seconds is advisory scheduling information, not a
                // deadline. Allow the adapter to finish the complete motion.
                break;
        }
    }

    // The application rejects overlapping motion steps, so at most one motion is active.
    if (active_motion_index_) {
        const auto index = *active_motion_index_;
        if (index + 1 < motions_.size() && motions_[index + 1].timing.start_time_seconds <= elapsed_seconds)
            motions_[index].held_next_step = true;
        return;
    }

    const auto due = std::ranges::find_if(motions_, [elapsed_seconds](const auto& scheduled) {
        return scheduled.state == StepState::Pending &&
               scheduled.timing.start_time_seconds <= elapsed_seconds;
    });
    if (due == motions_.end()) return;

    // Start the earliest overdue motion as soon as this timeline is free.
    // Because the schedule is sorted, later overdue motions will follow in
    // order and each will still run to completion.
    if (!motion_.start(due->plan)) {
        failDrill(stepFailure(describeStep(due - motions_.begin(), due->timing),
                              "could not start", motion_.lastError()));
        return;
    }

    due->observed_start = elapsed_seconds;
    due->state = StepState::Running;
    active_motion_index_ = static_cast<std::size_t>(due - motions_.begin());
}

void MotionOrchestrator::tickPositioningTimeline(double elapsed_seconds) {
    // First update the positioning that is already running, if there is one.
    if (active_positioning_index_) {
        auto& active = positionings_[*active_positioning_index_];
        const auto feedback = motion_.pollPositioningFeedback();
        switch (feedback.state) {
            case domain::ExecutionState::Succeeded:
                recordTiming("Positioning", *active_positioning_index_, {},
                             active.step.start_time_seconds, active.step.duration_seconds,
                             active.observed_start, elapsed_seconds, active.held_next_step, feedback.elapsed_seconds);
                active.state = StepState::Completed;
                active_positioning_index_.reset();
                break;
            case domain::ExecutionState::Failed:
                failDrill(stepFailure(describeStep(*active_positioning_index_, active.step),
                                      "failed", feedback.error));
                return;
            case domain::ExecutionState::Idle:
                // Ignore an unexpected Idle result for now. The scheduled
                // positioning remains active and will be polled again next tick.
                break;
            case domain::ExecutionState::Running:
                // duration_seconds is advisory scheduling information, not a
                // deadline. Allow the adapter to finish the full positioning.
                break;
        }
    }

    // The application rejects overlapping positioning steps, so at most one positioning is active.
    if (active_positioning_index_) {
        const auto index = *active_positioning_index_;
        if (index + 1 < positionings_.size() && positionings_[index + 1].step.start_time_seconds <= elapsed_seconds)
            positionings_[index].held_next_step = true;
        return;
    }

    const auto due = std::ranges::find_if(positionings_, [elapsed_seconds](const auto& scheduled) {
        return scheduled.state == StepState::Pending &&
               scheduled.step.start_time_seconds <= elapsed_seconds;
    });
    if (due == positionings_.end()) return;

    // Start the earliest overdue positioning as soon as this timeline is free.
    // Because the schedule is sorted, later overdue positionings will follow
    // in order and each will still run to completion.
    if (!motion_.start(due->step)) {
        failDrill(stepFailure(describeStep(due - positionings_.begin(), due->step),
                              "could not start", motion_.lastError()));
        return;
    }

    due->observed_start = elapsed_seconds;
    due->state = StepState::Running;
    active_positioning_index_ = static_cast<std::size_t>(due - positionings_.begin());
}

void MotionOrchestrator::failDrill(std::string reason) {
    // Cancellation can reset feedback on both lanes. Keep the original failure.
    failure_reason_ = std::move(reason);
    (void)motion_.cancel();
    state_ = domain::DrillState::Failed;
}

void MotionOrchestrator::recordTiming(const char* lane, std::size_t index, const std::string& movement,
    double scheduled, double duration, double started, double finished, bool held,
    std::optional<double> backend_duration) {
    // Both host schedule deviations and backend execution deviations are reportable.
    constexpr double tolerance_seconds = 0.1;
    const double observed_duration = finished - started;
    if (held || (backend_duration && std::abs(*backend_duration - duration) > tolerance_seconds) ||
        started - scheduled > tolerance_seconds ||
        std::abs(finished - (scheduled + duration)) > tolerance_seconds ||
        std::abs(observed_duration - duration) > tolerance_seconds) {
        warnings_.push_back({lane, index + 1, movement, scheduled, started,
                             duration, observed_duration, held, backend_duration});
    }
}

bool MotionOrchestrator::timelinesComplete() const {
    const auto completed = [](const auto& scheduled) {
        return scheduled.state == StepState::Completed;
    };
    return std::ranges::all_of(motions_, completed) &&
           std::ranges::all_of(positionings_, completed);
}

void MotionOrchestrator::tick() {
    if (state_ == domain::DrillState::Resetting) {
        tickReset();
        return;
    }
    if (state_ == domain::DrillState::Starting) {
        const auto timing = motion_.pollTimingCheck();
        if (!timing) return;
        if (!timing->empty()) {
            failure_reason_ = "Drill preflight failed: " + *timing;
            clearSchedule();
            state_ = domain::DrillState::Failed;
            return;
        }
        beginPlayback();
    }
    if (state_ != domain::DrillState::Running) return;

    const double elapsed_seconds = elapsedSeconds();
    tickMotionTimeline(elapsed_seconds);
    if (state_ != domain::DrillState::Running) return;

    tickPositioningTimeline(elapsed_seconds);
    if (state_ == domain::DrillState::Running && timelinesComplete()) {
        state_ = domain::DrillState::Completed;
    }
}

bool MotionOrchestrator::pause() {
    if (state_ != domain::DrillState::Running) return false;

    if ((active_motion_index_ || active_positioning_index_) && !motion_.pause()) return false;

    elapsed_before_pause_ += now_() - last_resumed_at_;
    state_ = domain::DrillState::Paused;
    return true;
}

bool MotionOrchestrator::resume() {
    if (state_ != domain::DrillState::Paused) return false;

    if ((active_motion_index_ || active_positioning_index_) && !motion_.resume()) return false;

    last_resumed_at_ = now_();
    state_ = domain::DrillState::Running;
    return true;
}

void MotionOrchestrator::clearSchedule() {
    motions_.clear();
    positionings_.clear();
    active_motion_index_.reset();
    active_positioning_index_.reset();
    elapsed_before_pause_ = Clock::duration::zero();
}

bool MotionOrchestrator::cancel() {
    if (state_ != domain::DrillState::Starting &&
        state_ != domain::DrillState::Resetting &&
        state_ != domain::DrillState::Running &&
        state_ != domain::DrillState::Paused) {
        return false;
    }

    // A cancelled preflight must never dispatch a step, even if the bridge has exited.
    const bool stopped = motion_.cancel();
    if (!stopped && state_ != domain::DrillState::Starting) {
        clearSchedule();
        state_ = domain::DrillState::Failed;
        return false;
    }

    clearSchedule();
    state_ = domain::DrillState::Cancelled;
    // TODO(reqSystemRestingPosition): engineer a VERIFIED controlled-cancel
    // routine (en-garde then lower blade). A generic cancellation must never
    // trigger an unvalidated recovery movement on live hardware.
    return true;
}

bool MotionOrchestrator::reset(const domain::MotionPlan& en_garde) {
    if (state_ == domain::DrillState::EmergencyStopped || state_ == domain::DrillState::Resetting ||
        state_ == domain::DrillState::Starting || state_ == domain::DrillState::Running ||
        state_ == domain::DrillState::Paused)
        return false;

    clearSchedule();
    warnings_.clear();
    failure_reason_.clear();
    returning_base_ = false;
    if (!motion_.start(en_garde)) {
        failDrill(stepFailure("Reset", "could not start En Garde", motion_.lastError()));
        return false;
    }
    state_ = domain::DrillState::Resetting;
    return true;
}

void MotionOrchestrator::tickReset() {
    const auto feedback = returning_base_ ? motion_.pollManualFeedback() : motion_.pollMotionFeedback();
    if (feedback.state == domain::ExecutionState::Running) return;
    if (feedback.state != domain::ExecutionState::Succeeded) {
        failDrill(stepFailure("Reset", returning_base_ ? "base return failed" : "En Garde failed",
                              feedback.error));
        return;
    }
    if (!returning_base_ && has_origin_) {
        if (!motion_.returnToOrigin()) {
            failDrill(stepFailure("Reset", "could not return the base", motion_.lastError()));
            return;
        }
        returning_base_ = true;
        return;
    }
    has_origin_ = false;
    state_ = domain::DrillState::Idle;
}

void MotionOrchestrator::latchEmergencyStop() {
    // TODO: Cancel/disable both hardware channels. Software orchestration must
    // not be the robot's safety-rated emergency-stop mechanism.
    (void)motion_.cancel();
    clearSchedule();
    state_ = domain::DrillState::EmergencyStopped;
}
} // namespace fencing::application
