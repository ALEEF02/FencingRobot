#include "core/application/FencingRobotApplication.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <utility>

namespace fencing::application {
namespace {

domain::MovementDefinition cut(const char* id, const char* name) {
	return {.id = id, .display_name = name, .duration_seconds = 0.9,
	        .built_in = true, .minimum_duration_seconds = 0.5, .maximum_duration_seconds = 1.5};
}

const auto& initialMovementLibrary() {
	static const std::array<domain::MovementDefinition, 16> movements{{
		{.id = "parry_3", .display_name = "Parry 3", .duration_seconds = 0.75,
		 .built_in = true, .minimum_duration_seconds = 0.3, .maximum_duration_seconds = 1.5},
		{.id = "parry_4", .display_name = "Parry 4", .duration_seconds = 0.75,
		 .built_in = true, .minimum_duration_seconds = 0.3, .maximum_duration_seconds = 1.5},
		{.id = "parry_5", .display_name = "Parry 5", .duration_seconds = 0.75,
		 .built_in = true, .minimum_duration_seconds = 0.3, .maximum_duration_seconds = 1.5},
		cut("parry_3_to_cut_3", "Parry 3 Riposte 3"),
		cut("parry_3_to_cut_4", "Parry 3 Riposte 4"),
		cut("parry_3_to_cut_5", "Parry 3 Riposte 5"),
		cut("parry_4_to_cut_3", "Parry 4 Riposte 3"),
		cut("parry_4_to_cut_4", "Parry 4 Riposte 4"),
		cut("parry_4_to_cut_5", "Parry 4 Riposte 5"),
		cut("parry_5_to_cut_3", "Parry 5 Riposte 3"),
		cut("parry_5_to_cut_4", "Parry 5 Riposte 4"),
		cut("parry_5_to_cut_5", "Parry 5 Riposte 5"),
		cut("cut_3", "Cut 3"),
		cut("cut_4", "Cut 4"),
		cut("cut_5", "Cut 5"),
		{.id = "en_garde", .display_name = "En Garde", .duration_seconds = 0.5,
		 .built_in = true, .minimum_duration_seconds = 0.4, .maximum_duration_seconds = 0.5},
	}};
	return movements;
}

void seedInitialData(ports::driven::ForPersistingRobotData& data) {
	bool new_library = true;
	for (const auto& movement : initialMovementLibrary()) {
		// Persistence adapters store the library; they do not decide its contents.
		if (data.findMovement(movement.id)) {
			new_library = false;
		} else if (!data.saveMovement(movement)) {
			throw std::runtime_error("Unable to store initial movement: " + movement.id);
		}
	}

	const auto& motions = initialMovementLibrary();

	// Seed once alongside the built-ins so a deleted sample stays deleted.
	if (new_library && !data.findDrill("sample")) {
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

bool FencingRobotApplication::deleteDrill(const std::string& id) {
	if (id.empty()) return reject("Select a saved drill to delete");
	if (!data_.deleteDrill(id)) return reject("Unable to delete the saved drill");
	if (selected_drill_id_ == id) selectDrill({}, false);
	return accepted();
}

bool FencingRobotApplication::checkReadiness(std::size_t motion_count) {
	if (!config_.calibrated || config_.handedness == domain::Handedness::Unknown)
		return rejectDrill("Robot requires calibrated motors and valid handedness");
	if (!health_.readHealth().healthy) return rejectDrill("Hardware health check failed");
	const auto power = power_.readPower();
	if (!power.valid) return rejectDrill("Power status unavailable");
	// TODO(reqSystemDrillRequiredEnergy): replace DEMO-ONLY estimate with a
	// measured and conservative energy + peak-power model before live use.
	// THIS SHOULD PROBABLY COME FROM A PORT/ADAPTER!
	const double demo_estimated_joules = static_cast<double>(motion_count) * 10.0;
	if (power.available_energy_joules < demo_estimated_joules)
		return rejectDrill("Insufficient simulated energy");
	return true;
}

bool FencingRobotApplication::startDrill(const std::string& id) {
	if (shutdown_pending_) return reject("Shutdown confirmation is open");
	if (drillState() == domain::DrillState::EmergencyStopped)
		return reject("Emergency stop latched");
	if (!isIdleForManualControl()) return reject("A drill, reset or manual movement is already active");
	auto drill = data_.findDrill(id);
	if (!drill) return reject("Drill not found");
	if (auto issue = validateDrill(*drill); !issue.empty()) return rejectDrill(issue);
	if (!checkReadiness(drill->motion_steps.size())) return false;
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
	    drillState() != domain::DrillState::Resetting &&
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
	if (shutdown_pending_) return reject("Shutdown confirmation is open");
	if (drillState() != domain::DrillState::Paused) return reject("Resume requires a paused drill");
	if (!orchestrator_.resume()) return reject("Backend rejected resume", domain::CommandError::BackendUnavailable);
	return accepted();
}

void FencingRobotApplication::selectDrill(const std::string& id, bool unsaved) {
	selected_drill_id_ = id;
	unsaved_edits_ = unsaved;
}

bool FencingRobotApplication::startCurrentDrill() {
	if (unsaved_edits_) return reject("Save the current edits on board before starting remotely");
	if (selected_drill_id_.empty()) return reject("Select a saved drill on board first");
	return startDrill(selected_drill_id_);
}

bool FencingRobotApplication::resetDrill() {
	if (shutdown_pending_) return reject("Shutdown confirmation is open");
	if (drillState() == domain::DrillState::EmergencyStopped) return reject("Emergency stop latched");
	if (drillState() == domain::DrillState::Resetting) return reject("Reset already in progress");
	// Stop the current activity before checking whether recovery motion can begin.
	if (manual_state_ == domain::ExecutionState::Running) {
		if (!motion_.cancel()) return reject("Could not stop manual movement", domain::CommandError::BackendUnavailable);
		manual_state_ = domain::ExecutionState::Idle;
	} else if (!isIdleForManualControl() && !cancelDrill()) {
		return false;
	}
	if (!checkReadiness(1)) return false;
	const auto guard = std::ranges::find(movements_, "en_garde", &domain::MovementDefinition::id);
	if (guard == movements_.end()) return rejectDrill("En Garde is unavailable");
	manual_state_ = domain::ExecutionState::Idle;
	if (!orchestrator_.reset({*guard, config_.handedness, guard->duration_seconds}))
		return reportDrillFailure(last_drill_id_);
	return accepted();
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
	if (shutdown_pending_) return reject("Shutdown confirmation is open");
	if (!std::isfinite(distance_m) || distance_m == 0 || std::abs(distance_m) > 1.0)
		return reject("Distance must be nonzero and between -1 and 1 metre", domain::CommandError::InvalidInput);
	if (!isIdleForManualControl()) return reject("Manual base control requires idle state");
	// TODO: validated speed/stability limits and dead-man timeout are required.
	if (!motion_.commandManualAxialMovement(distance_m))
		return reject("Backend rejected manual movement", domain::CommandError::BackendUnavailable);
	manual_state_ = domain::ExecutionState::Running;
	// A manual adjustment supersedes the last run's origin, including partial travel.
	orchestrator_.discardOrigin();
	return accepted();
}

bool FencingRobotApplication::requestManualRotation(double degrees) {
	if (shutdown_pending_) return reject("Shutdown confirmation is open");
	if (!isIdleForManualControl()) return reject("Rotation requires idle state");
	if (!std::isfinite(degrees)) return reject("Invalid rotation", domain::CommandError::InvalidInput);
	if (!motion_.commandManualRotation(degrees))
		return reject("Backend rejected rotation", domain::CommandError::BackendUnavailable);
	orchestrator_.discardOrigin();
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
			orchestrator_.runNumber(), orchestrator_.completedWarnings(), manual_state_, command_error_,
			last_drill_failure_};
}
bool FencingRobotApplication::saveMovement(const domain::MovementDefinition& movement) {
	// TODO(reqFunctionalCreateMoves): implement range, collision, start/end,
	// path, and time validation before allowing user-authored moves.
	(void)movement;
	return reject("Movement authoring not implemented (Could requirement)");
}
bool FencingRobotApplication::rejectDrill(std::string reason, domain::CommandError error) {
	// A rejected preflight may never get a playback run number. Keep it distinct
	// from both earlier attempts and unrelated remote command responses.
	const auto sequence = last_drill_failure_ ? last_drill_failure_->sequence + 1 : 1;
	last_drill_failure_ = domain::DrillFailure{sequence, orchestrator_.runNumber(), reason};
	return reject(std::move(reason), error);
}

bool FencingRobotApplication::reportDrillFailure(const std::string& id) {
	const auto& reason = orchestrator_.failureReason();
	std::cerr << "Drill " << id << " failed: " << reason << '\n';
	return rejectDrill(reason.empty() ? "Motion backend rejected drill" : reason,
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
