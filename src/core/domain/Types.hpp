#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace fencing::domain {

enum class Handedness { Unknown, Left, Right };
enum class DrillState { Idle, Starting, Running, Paused, Resetting, Completed, Cancelled, Failed, EmergencyStopped };
enum class CommandError { None, InvalidInput, InvalidState, BackendUnavailable };
enum class ExecutionState { Idle, Running, Succeeded, Failed };

inline const char* toString(ExecutionState state) {
    switch (state) {
        case ExecutionState::Idle: return "Idle";
        case ExecutionState::Running: return "Running";
        case ExecutionState::Succeeded: return "Succeeded";
        case ExecutionState::Failed: return "Failed";
    }
    return "Unknown";
}

struct ExecutionFeedback {
    ExecutionState state{ExecutionState::Idle};
    // Active time on the adapter's own clock, sampled at completion.
    std::optional<double> elapsed_seconds;
    std::string error;
};

inline const char* toString(DrillState state) {
    switch (state) {
        case DrillState::Idle: return "Idle";
        case DrillState::Starting: return "Starting";
        case DrillState::Running: return "Running";
        case DrillState::Paused: return "Paused";
        case DrillState::Resetting: return "Resetting";
        case DrillState::Completed: return "Completed";
        case DrillState::Cancelled: return "Cancelled";
        case DrillState::Failed: return "Failed";
        case DrillState::EmergencyStopped: return "EmergencyStopped";
    }
    return "Unknown";
}

struct JointWaypoint {
    double seconds_from_start{};
    // Domain-unit convention: joint positions in radians. No ROS/LeRobot types.
    std::vector<double> positions_radians;
};

struct MovementDefinition {
    std::string id;
    std::string display_name;
    std::vector<std::string> joint_names;
    std::vector<JointWaypoint> waypoints;
    double duration_seconds{}; // Default for a new occurrence.
    bool built_in{false};
    double minimum_duration_seconds{duration_seconds};
    double maximum_duration_seconds{duration_seconds};
};

struct PositioningStep {
    double start_time_seconds{};
    double speed_mps{};
    double duration_seconds{};
};

struct MotionStep {
    std::string movement_id;
    double start_time_seconds{};
    double duration_seconds{};
};

struct Drill {
    std::string id;
    std::string name;
    std::vector<MotionStep> motion_steps;
    std::vector<PositioningStep> positioning_steps;
};

struct MotionPlan {
    MovementDefinition blade_movement;
    Handedness handedness{Handedness::Unknown};
    double requested_duration_seconds{blade_movement.duration_seconds};
};

struct TimingWarning {
    std::string lane;
    std::size_t step_number{};
    std::string movement_id;
    double scheduled_start{};
    double observed_start{};
    double requested_duration{};
    double observed_duration{};
    bool held_next_step{};
    std::optional<double> backend_duration;
};

struct RobotConfiguration {
    Handedness handedness{Handedness::Unknown};
    bool calibrated{false};
};

struct PowerSnapshot {
    bool valid{false};
    double charge_percent{};
    double available_energy_joules{};
    bool charging{false};
    bool fully_charged{false};
};

struct HealthSnapshot {
    bool healthy{false};
    std::vector<std::string> faults;
};

struct DrillFailure {
    std::size_t sequence{};
    std::size_t run_number{};
    std::string diagnostic;
};

struct RobotStatus {
    DrillState drill_state{DrillState::Idle};
    PowerSnapshot power;
    HealthSnapshot health;
    RobotConfiguration configuration;
    std::string last_error;
    std::size_t run_number{};
    std::vector<TimingWarning> timing_warnings;
    ExecutionState manual_state{ExecutionState::Idle};
    CommandError command_error{CommandError::None};
    std::optional<DrillFailure> last_drill_failure;
};

} // namespace fencing::domain
