#include "core/application/FencingRobotApplication.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <utility>

namespace fencing::application {
namespace {

const std::array<domain::MovementDefinition, 7>& initialMovementLibrary() {
	static const std::array<domain::MovementDefinition, 7> movements{{
		{.id = "parry_3", .display_name = "Parry 3", .duration_seconds = 0.4,
		 .built_in = true, .minimum_duration_seconds = 0.25, .maximum_duration_seconds = 0.5},
		{.id = "parry_4", .display_name = "Parry 4", .duration_seconds = 0.4,
		 .built_in = true, .minimum_duration_seconds = 0.25, .maximum_duration_seconds = 0.5},
		{.id = "parry_5", .display_name = "Parry 5", .duration_seconds = 0.4,
		 .built_in = true, .minimum_duration_seconds = 0.25, .maximum_duration_seconds = 0.5},
		{.id = "cut_3", .display_name = "Cut 3", .duration_seconds = 0.5,
		 .built_in = true, .minimum_duration_seconds = 0.4, .maximum_duration_seconds = 0.75},
		{.id = "cut_4", .display_name = "Cut 4", .duration_seconds = 0.5,
		 .built_in = true, .minimum_duration_seconds = 0.4, .maximum_duration_seconds = 0.75},
		{.id = "cut_5", .display_name = "Cut 5", .duration_seconds = 0.5,
		 .built_in = true, .minimum_duration_seconds = 0.4, .maximum_duration_seconds = 0.75},
		{.id = "en_garde", .display_name = "En Garde", .duration_seconds = 0.5,
		 .built_in = true, .minimum_duration_seconds = 0.4, .maximum_duration_seconds = 0.5},
	}};
	return movements;
}

void seedInitialData(ports::driven::ForPersistingRobotData& data) {
	for (const auto& movement : initialMovementLibrary()) {
		// Persistence adapters store the library; they do not decide its contents.
		if (!data.findMovement(movement.id) && !data.saveMovement(movement))
			throw std::runtime_error("Unable to store initial movement: " + movement.id);
	}

	const auto& motions = initialMovementLibrary();

	if (!data.findDrill("sample")) {
		const domain::Drill sample{
			.id = "sample",
			.name = "Sample drill",
			.motion_steps = {
				{"cut_3", 0.0, std::ranges::find(motions, "cut_3", &domain::MovementDefinition::id)->duration_seconds},
				{"parry_5", std::ranges::find(motions, "cut_3", &domain::MovementDefinition::id)->duration_seconds, std::ranges::find(motions, "parry_5", &domain::MovementDefinition::id)->duration_seconds},
				{"en_garde", std::ranges::find(motions, "cut_3", &domain::MovementDefinition::id)->duration_seconds + std::ranges::find(motions, "parry_5", &domain::MovementDefinition::id)->duration_seconds + 0.5, std::ranges::find(motions, "en_garde", &domain::MovementDefinition::id)->duration_seconds},
				{"cut_4", std::ranges::find(motions, "cut_3", &domain::MovementDefinition::id)->duration_seconds + std::ranges::find(motions, "parry_5", &domain::MovementDefinition::id)->duration_seconds + 0.5 + std::ranges::find(motions, "en_garde", &domain::MovementDefinition::id)->duration_seconds, std::ranges::find(motions, "cut_4", &domain::MovementDefinition::id)->duration_seconds},
			},
			.positioning_steps = {
				{0.0, 0.5, 1.0},
				{1.5, -1.0, 0.5},
			}
		};
		if (!data.saveDrill(sample))
			throw std::runtime_error("Unable to store the initial sample drill");
	}
}

// Compare half-open intervals at the editor's millisecond precision.
template <typename Step>
std::string checkInterval(const std::vector<Step>& lane, const Step& step,
						  std::optional<std::size_t> replacing, const char* name) {
	const double start = std::round(step.start_time_seconds * 1000);
	const double end = std::round((step.start_time_seconds + step.duration_seconds) * 1000);
	if (!std::isfinite(start) || !std::isfinite(end) || step.start_time_seconds < 0 || end <= start)
		return std::string("Invalid ") + name + " interval";
	for (std::size_t i = 0; i < lane.size(); ++i) {
		if (i == replacing) continue;
		const auto& other = lane[i];
		const double other_start = std::round(other.start_time_seconds * 1000);
		const double other_end = std::round((other.start_time_seconds + other.duration_seconds) * 1000);
		if (start < other_end && other_start < end)
			return std::string("Overlaps ") + name + " step " + std::to_string(i + 1);
	}
	return {};
}

} // namespace

FencingRobotApplication::FencingRobotApplication(
	ports::driven::ForExecutingRobotMotion& motion,
	ports::driven::ForCalibratingMotionHardware& calibration,
	ports::driven::ForPersistingRobotData& data,
	ports::driven::ForReadingPowerState& power,
	ports::driven::ForReadingHardwareHealth& health,
	ports::driven::ForEnteringSafePowerState& safe_power,
	MotionOrchestrator::Now now)
	: motion_(motion), calibration_(calibration), data_(data), power_(power),
	  health_(health), safe_power_(safe_power), orchestrator_(motion, std::move(now)),
	  config_(data.loadConfiguration()) {
	seedInitialData(data_);
	movements_ = data_.listMovements();
	const auto& built_ins = initialMovementLibrary();
	for (auto& movement : movements_) {
		const auto policy = std::ranges::find(built_ins, movement.id, &domain::MovementDefinition::id);
		if (policy != built_ins.end()) {
			movement.duration_seconds = policy->duration_seconds;
			movement.minimum_duration_seconds = policy->minimum_duration_seconds;
			movement.maximum_duration_seconds = policy->maximum_duration_seconds;
		}
	}
}

bool FencingRobotApplication::reject(std::string reason, domain::CommandError error) {
	command_error_ = error;
	last_error_ = std::move(reason);
	return false;
}

bool FencingRobotApplication::accepted() {
	command_error_ = domain::CommandError::None;
	last_error_.clear();
	return true;
}

std::vector<domain::Drill> FencingRobotApplication::listDrills() const {
	return data_.listDrills();
}

std::vector<domain::MovementDefinition> FencingRobotApplication::listMovements() const {
	return movements_;
}

std::string FencingRobotApplication::validateStep(const domain::Drill& drill,
	const domain::MotionStep& step, std::optional<std::size_t> replacing) const {
	const auto movement = std::ranges::find(movements_, step.movement_id, &domain::MovementDefinition::id);
	if (movement == movements_.end()) return "Unknown movement: " + step.movement_id;
	if (!std::isfinite(step.duration_seconds) ||
		step.duration_seconds < movement->minimum_duration_seconds - 1e-9 ||
		step.duration_seconds > movement->maximum_duration_seconds + 1e-9)
		return movement->display_name + " duration is outside its permitted range";
	return checkInterval(drill.motion_steps, step, replacing, "motion");
}

std::string FencingRobotApplication::validateStep(const domain::Drill& drill,
	const domain::PositioningStep& step, std::optional<std::size_t> replacing) const {
	if (!std::isfinite(step.speed_mps) || step.speed_mps == 0) return "Invalid positioning speed";
	return checkInterval(drill.positioning_steps, step, replacing, "positioning");
}

std::string FencingRobotApplication::validateDrill(const domain::Drill& drill) const {
	if (drill.id.empty() || drill.name.empty() || drill.motion_steps.empty())
		return "Drill needs an id, name, and at least one motion step";
	for (std::size_t i = 0; i < drill.motion_steps.size(); ++i) {
		const auto issue = validateStep(drill, drill.motion_steps[i], i);
		if (!issue.empty()) return "Motion step " + std::to_string(i + 1) + ": " + issue;
	}
	for (std::size_t i = 0; i < drill.positioning_steps.size(); ++i) {
		const auto issue = validateStep(drill, drill.positioning_steps[i], i);
		if (!issue.empty()) return "Positioning step " + std::to_string(i + 1) + ": " + issue;
	}
	return {};
}

bool FencingRobotApplication::saveDrill(const domain::Drill& drill) {
	if (auto issue = validateDrill(drill); !issue.empty()) return reject(issue);
	if (!data_.saveDrill(drill)) return reject("Unable to store drill");
	return accepted();
}

bool FencingRobotApplication::startDrill(const std::string& id) {
	if (drillState() == domain::DrillState::EmergencyStopped)
		return reject("Emergency stop latched; reset procedure not implemented");
	auto drill = data_.findDrill(id);
	if (!drill) return reject("Drill not found");
	if (auto issue = validateDrill(*drill); !issue.empty()) return reject(issue);
	if (!config_.calibrated || config_.handedness == domain::Handedness::Unknown)
		return reject("Robot requires calibrated motors and valid handedness");
	if (!health_.readHealth().healthy) return reject("Hardware health check failed");
	const auto power = power_.readPower();
	if (!power.valid) return reject("Power status unavailable");
	// TODO(reqSystemDrillRequiredEnergy): replace DEMO-ONLY estimate with a
	// measured and conservative energy + peak-power model before live use.
	// THIS SHOULD PROBABLY COME FROM A PORT/ADAPTER!
	const double demo_estimated_joules = static_cast<double>(drill->motion_steps.size()) * 10.0;
	if (power.available_energy_joules < demo_estimated_joules)
		return reject("Insufficient simulated energy");
	if (!isIdleForManualControl()) return reject("A drill or manual movement is already active");
	std::vector<domain::MotionPlan> plans;
	for (const auto& step : drill->motion_steps) {
		const auto movement = std::ranges::find(movements_, step.movement_id, &domain::MovementDefinition::id);
		plans.push_back({*movement, config_.handedness, step.duration_seconds});
	}
	if (!orchestrator_.start(*drill, std::move(plans))) {
		return reportDrillFailure(id);
	}
	if (drillState() == domain::DrillState::Starting) pending_drill_id_ = id;
	else last_drill_id_ = id;
	return accepted();
}

bool FencingRobotApplication::cancelDrill() {
	if (drillState() != domain::DrillState::Starting && drillState() != domain::DrillState::Running &&
	    drillState() != domain::DrillState::Paused) return reject("No active drill");
	if (!orchestrator_.cancel()) return reject("Backend rejected cancellation", domain::CommandError::BackendUnavailable);
	pending_drill_id_.clear();
	return accepted();
}

domain::DrillState FencingRobotApplication::drillState() const {
	return orchestrator_.state();
}

bool FencingRobotApplication::pauseDrill() {
	if (drillState() != domain::DrillState::Running) return reject("Pause requires a running drill");
	if (!orchestrator_.pause()) return reject("Backend rejected pause", domain::CommandError::BackendUnavailable);
	return accepted();
}

bool FencingRobotApplication::resumeDrill() {
	if (drillState() != domain::DrillState::Paused) return reject("Resume requires a paused drill");
	if (!orchestrator_.resume()) return reject("Backend rejected resume", domain::CommandError::BackendUnavailable);
	return accepted();
}

bool FencingRobotApplication::restartDrill() {
	if (drillState() == domain::DrillState::Starting) return reject("A drill is starting");
	if (last_drill_id_.empty()) return reject("No previous drill");
	if ((drillState() == domain::DrillState::Running || drillState() == domain::DrillState::Paused)
	    && !cancelDrill()) return false;
	return startDrill(last_drill_id_);
}

bool FencingRobotApplication::isIdleForManualControl() const {
	if (manual_state_ == domain::ExecutionState::Running) return false;
	switch (drillState()) {
		case domain::DrillState::Idle:
		case domain::DrillState::Completed:
		case domain::DrillState::Cancelled:
		case domain::DrillState::Failed: return true;
		default: return false;
	}
}

bool FencingRobotApplication::requestManualAxialMovement(double distance_m) {
	if (!std::isfinite(distance_m) || distance_m == 0 || std::abs(distance_m) > 1.0)
		return reject("Distance must be nonzero and between -1 and 1 metre", domain::CommandError::InvalidInput);
	if (!isIdleForManualControl()) return reject("Manual base control requires idle state");
	// TODO: validated speed/stability limits and dead-man timeout are required.
	if (!motion_.commandManualAxialMovement(distance_m))
		return reject("Backend rejected manual movement", domain::CommandError::BackendUnavailable);
	manual_state_ = domain::ExecutionState::Running;
	return accepted();
}

bool FencingRobotApplication::requestManualRotation(double degrees) {
	if (!isIdleForManualControl()) return reject("Rotation requires idle state");
	if (!std::isfinite(degrees)) return reject("Invalid rotation", domain::CommandError::InvalidInput);
	if (!motion_.commandManualRotation(degrees))
		return reject("Backend rejected rotation", domain::CommandError::BackendUnavailable);
	return accepted();
}

void FencingRobotApplication::requestEmergencyStop() {
	// Demonstrates domain latching only. NEVER rely on this for real E-stop.
	orchestrator_.latchEmergencyStop();
	pending_drill_id_.clear();
	manual_state_ = domain::ExecutionState::Idle;
	command_error_ = domain::CommandError::None;
	safe_power_.requestEmergencyShutdown();
	last_error_ = "Emergency stop latched";
}
bool FencingRobotApplication::configureHandedness(domain::Handedness handedness) {
	if (!isIdleForManualControl())
		return reject("Handedness can only change while idle");

	if (handedness == domain::Handedness::Unknown)
		return reject("Unknown Handedness selection");
	// TODO: read mechanical handedness sensing and validate physical alignment.
	config_.handedness = handedness;
	if (!data_.saveConfiguration(config_)) return reject("Failed to persist handedness");
	return accepted();
}
bool FencingRobotApplication::calibrateRobot() {
	if (!isIdleForManualControl()) return reject("Calibration requires idle state");
	if (!calibration_.calibrateMotorRanges()) return reject("Calibration adapter failed");
	// TODO: persist actual per-joint calibration results, not just this flag.
	config_.calibrated = true;
	if (!data_.saveConfiguration(config_)) return reject("Failed to persist calibration");
	return accepted();
}
domain::RobotConfiguration FencingRobotApplication::configuration() const { return config_; }
domain::RobotStatus FencingRobotApplication::checkRobotStatus() const {
	return {drillState(), power_.readPower(), health_.readHealth(), config_, last_error_,
			orchestrator_.runNumber(), orchestrator_.completedWarnings(), manual_state_, command_error_};
}
bool FencingRobotApplication::saveMovement(const domain::MovementDefinition& movement) {
	// TODO(reqFunctionalCreateMoves): implement range, collision, start/end,
	// path, and time validation before allowing user-authored moves.
	(void)movement;
	return reject("Movement authoring not implemented (Could requirement)");
}
bool FencingRobotApplication::reportDrillFailure(const std::string& id) {
	const auto& reason = orchestrator_.failureReason();
	std::cerr << "Drill " << id << " failed: " << reason << '\n';
	return reject(reason.empty() ? "Motion backend rejected drill" : reason,
	              domain::CommandError::BackendUnavailable);
}

void FencingRobotApplication::tick() {
	if (manual_state_ == domain::ExecutionState::Running) {
		const auto feedback = motion_.pollManualFeedback();
		manual_state_ = feedback.state;
		if (manual_state_ == domain::ExecutionState::Failed) {
			const auto message = feedback.error.empty() ? "Manual movement failed" :
			                     "Manual movement failed: " + feedback.error;
			reject(message, domain::CommandError::BackendUnavailable);
		}
	}
	const auto previous = drillState();
	orchestrator_.tick();
	if (previous != drillState() && drillState() == domain::DrillState::Failed)
		reportDrillFailure(previous == domain::DrillState::Starting ? pending_drill_id_ : last_drill_id_);
	if (previous == domain::DrillState::Starting && drillState() != previous) {
		if (drillState() == domain::DrillState::Running || drillState() == domain::DrillState::Completed)
			last_drill_id_ = pending_drill_id_;
		pending_drill_id_.clear();
	}
}
} // namespace fencing::application
