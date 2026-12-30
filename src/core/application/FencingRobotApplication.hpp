#pragma once
#include "core/application/MotionOrchestrator.hpp"
#include "core/ports/driving/ForAuthoringMovements.hpp"
#include "core/ports/driving/ForConfiguringRobot.hpp"
#include "core/ports/driving/ForManagingDrills.hpp"
#include "core/ports/driving/ForMonitoringRobot.hpp"
#include "core/ports/driving/ForDrillOperation.hpp"
#include "core/ports/driven/ForCalibratingMotionHardware.hpp"
#include "core/ports/driven/ForEnteringSafePowerState.hpp"
#include "core/ports/driven/ForPersistingRobotData.hpp"
#include "core/ports/driven/ForReadingHardwareHealth.hpp"
#include "core/ports/driven/ForReadingPowerState.hpp"
#include <string>

namespace fencing::application {

// Application = the HEXAGON. Owns domain contracts, depends ONLY on ports.
// Inputs are the five DRIVING interfaces; outputs are the six DRIVEN ports.
class FencingRobotApplication final :
	public ports::driving::ForManagingDrills,
	public ports::driving::ForDrillOperation,
	public ports::driving::ForConfiguringRobot,
	public ports::driving::ForMonitoringRobot,
	public ports::driving::ForAuthoringMovements {
        
        public:
            FencingRobotApplication(
                ports::driven::ForExecutingRobotMotion& motion,
                ports::driven::ForCalibratingMotionHardware& calibration,
                ports::driven::ForPersistingRobotData& data,
                ports::driven::ForReadingPowerState& power,
                ports::driven::ForReadingHardwareHealth& health,
                ports::driven::ForEnteringSafePowerState& safe_power,
                MotionOrchestrator::Now now = std::chrono::steady_clock::now);

            // ForManagingDrills
            std::vector<domain::Drill> listDrills() const override;
            std::vector<domain::MovementDefinition> listMovements() const override;
            std::string validateStep(const domain::Drill&, const domain::MotionStep&,
                                     std::optional<std::size_t> replacing = {}) const override;
            std::string validateStep(const domain::Drill&, const domain::PositioningStep&,
                                     std::optional<std::size_t> replacing = {}) const override;
            bool saveDrill(const domain::Drill& drill) override;
            bool deleteDrill(const std::string& id) override;

            // ForDrillOperation
            domain::DrillState drillState() const override;
            void setShutdownPending(bool pending) override { shutdown_pending_ = pending; }
            bool startDrill(const std::string& drill_id) override;
            void selectDrill(const std::string& drill_id, bool unsaved) override;
            bool cancelDrill() override;
            bool pauseDrill() override;
            bool resumeDrill() override;
            bool startCurrentDrill() override;
            bool resetDrill() override;
            bool requestManualAxialMovement(double distance_m) override;
            bool requestManualRotation(double degrees) override;
            void requestEmergencyStop() override;

            // ForConfiguringRobot
            bool configureHandedness(domain::Handedness handedness) override;
            bool calibrateRobot() override;
            domain::RobotConfiguration configuration() const override;

            // ForMonitoringRobot
            domain::RobotStatus checkRobotStatus() const override;

            // ForAuthoringMovements
            bool saveMovement(const domain::MovementDefinition& movement) override;

            // Called periodically by the process entrypoint; no Qt timer in the core.
            void tick();

        private:
            bool isIdleForManualControl() const;
            bool checkReadiness(std::size_t motion_count);
            bool reject(std::string reason, domain::CommandError error = domain::CommandError::InvalidState);
            bool accepted();
            bool reportDrillFailure(const std::string& id);
            bool rejectDrill(std::string reason, domain::CommandError error = domain::CommandError::InvalidState);
            std::string validateDrill(const domain::Drill& drill) const;
            std::vector<domain::MovementDefinition> movements_;

            ports::driven::ForExecutingRobotMotion& motion_;
            ports::driven::ForCalibratingMotionHardware& calibration_;
            ports::driven::ForPersistingRobotData& data_;
            ports::driven::ForReadingPowerState& power_;
            ports::driven::ForReadingHardwareHealth& health_;
            ports::driven::ForEnteringSafePowerState& safe_power_;
            MotionOrchestrator orchestrator_;
            domain::RobotConfiguration config_;
            std::string last_drill_id_;
            std::string selected_drill_id_;
            bool unsaved_edits_{};
            bool shutdown_pending_{};
            std::string pending_drill_id_;
            std::string last_error_;
            std::optional<domain::DrillFailure> last_drill_failure_;
            domain::CommandError command_error_{domain::CommandError::None};
            domain::ExecutionState manual_state_{domain::ExecutionState::Idle};
};
} // namespace fencing::application
