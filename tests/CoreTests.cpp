#include "adapters/calibration/PlaceholderCalibrationAdapters.hpp"
#include "adapters/health/PlaceholderHealthAdapter.hpp"
#include "adapters/motion/SimulatedMotionAdapter.hpp"
#include "adapters/persistence/InMemoryRobotDataAdapter.hpp"
#include "adapters/power/PlaceholderPowerAdapter.hpp"
#include "adapters/safety/PlaceholderSafePowerAdapter.hpp"
#include "core/application/FencingRobotApplication.hpp"
#include <cstdlib>
#include <chrono>
#include <iostream>
#include <algorithm>
#include <cmath>

#define CHECK(expr) do { if (!(expr)) { \
    std::cerr << "FAIL: " << #expr << " at line " << __LINE__ << "\n"; \
    return EXIT_FAILURE; \
} } while(false)

int main() {
    using namespace fencing;
    using namespace std::chrono_literals;
    std::chrono::steady_clock::time_point host_time{}, playback_time{};
    adapters::SimulatedMotionAdapter motion([&] { return playback_time; });
    adapters::SimulatedCalibrationAdapter calibration;
    adapters::InMemoryRobotDataAdapter data;
    adapters::DemoPowerAdapter power;
    adapters::DemoHealthAdapter health;
    adapters::DemoSafePowerAdapter safe;
    CHECK(data.listMovements().empty());
    CHECK(!data.findDrill("sample"));
    // Keep timing scenarios independent of the installation's motion policies.
    CHECK(data.saveMovement({.id = "timing_fixture", .display_name = "Timing fixture",
                             .duration_seconds = 1.5, .minimum_duration_seconds = 0.75,
                             .maximum_duration_seconds = 3.0}));
    application::FencingRobotApplication app(motion, calibration, data, power, health, safe, [&] { return host_time; });
    const auto advance = [&](auto host, auto playback) {
        host_time += host;
        playback_time += playback;
        app.tick();
    };
    const auto built_ins = app.listMovements();
    CHECK(std::ranges::count(built_ins, true, &domain::MovementDefinition::built_in) == 16);
    for (int cut = 3; cut <= 5; ++cut) {
        const auto id = "cut_" + std::to_string(cut);
        const auto reference = data.findMovement(id);
        CHECK(reference);
        for (int parry = 3; parry <= 5; ++parry) {
            const auto move = data.findMovement("parry_" + std::to_string(parry) + "_to_" + id);
            CHECK(move && move->built_in);
            CHECK(move->duration_seconds == reference->duration_seconds);
            CHECK(move->minimum_duration_seconds == reference->minimum_duration_seconds);
            CHECK(move->maximum_duration_seconds == reference->maximum_duration_seconds);
        }
    }
    CHECK(data.findDrill("sample")->motion_steps.size() == 4);

    CHECK(!app.startDrill("sample") && "Unknown handedness/uncalibrated: fail closed");
    CHECK(app.configureHandedness(domain::Handedness::Right));
    CHECK(app.calibrateRobot());
    domain::MotionPlan invalid_plan{};
    invalid_plan.requested_duration_seconds = -1.0;
    const auto invalid_timing = motion.checkTiming({invalid_plan});
    CHECK(invalid_timing && !invalid_timing->empty());
    const domain::Drill short_drill{
        .id = "short_test", .name = "Independent lanes",
        .motion_steps = {{"timing_fixture", 0.0, 0.75}, {"timing_fixture", 0.75, 1.25}},
        .positioning_steps = {{0.0, 0.1, 2.5}},
    };
    const auto catalog = app.listMovements();
    for (const auto& def : catalog) {
        CHECK(def.minimum_duration_seconds > 0 && def.minimum_duration_seconds <= def.duration_seconds);
        CHECK(def.duration_seconds <= def.maximum_duration_seconds);
    }
    auto invalid = short_drill;
    invalid.motion_steps[0].duration_seconds = 0.5;
    CHECK(!app.saveDrill(invalid));
    invalid.motion_steps[0].duration_seconds = 0.8;
    CHECK(!app.saveDrill(invalid)); // same-lane overlap
    invalid.motion_steps[0].duration_seconds = 3.1;
    CHECK(!app.saveDrill(invalid));
    CHECK(app.saveDrill(short_drill));
    CHECK(!app.startCurrentDrill());
    app.selectDrill("short_test", true);
    CHECK(!app.startCurrentDrill());
    app.selectDrill("short_test", false);
    CHECK(app.startCurrentDrill());
    CHECK(!app.requestManualAxialMovement(0.1));
    advance(750ms, 750ms);
    CHECK(motion.startedMovements().size() == 2);
    advance(1250ms, 1250ms);
    CHECK(app.drillState() == domain::DrillState::Running); // positioning still active
    CHECK(app.pauseDrill());
    advance(5s, 5s);
    CHECK(app.resumeDrill());
    advance(499ms, 499ms);
    CHECK(app.drillState() == domain::DrillState::Running);
    advance(1ms, 1ms);
    CHECK(app.drillState() == domain::DrillState::Completed);
    CHECK(app.checkRobotStatus().timing_warnings.empty());

    // The backend clock falls behind while the first lane is occupied.
    CHECK(app.startCurrentDrill());
    advance(750ms, 600ms);
    CHECK(motion.startedMovements().size() == 3);
    advance(150ms, 150ms);
    CHECK(motion.startedMovements().size() == 4);
    CHECK(app.checkRobotStatus().timing_warnings.empty());
    advance(1250ms, 1250ms);
    advance(500ms, 500ms);
    CHECK(app.drillState() == domain::DrillState::Completed);
    const auto report = app.checkRobotStatus();
    CHECK(report.timing_warnings.size() == 3);
    const auto& first = report.timing_warnings.front();
    CHECK(first.step_number == 1 && first.movement_id == "timing_fixture" && first.held_next_step);
    CHECK(std::abs(first.observed_duration - 0.90) < 1e-6);
    CHECK(first.backend_duration && std::abs(*first.backend_duration - 0.75) < 1e-6);
    CHECK(report.timing_warnings[1].step_number == 2);
    CHECK(report.timing_warnings[2].lane == "Positioning");
    // The host observes an on-time drill while the backend measures a longer active interval.
    CHECK(app.startCurrentDrill());
    advance(750ms, 950ms);
    advance(1250ms, 1250ms);
    advance(500ms, 500ms);
    const auto backend_report = app.checkRobotStatus();
    CHECK(backend_report.drill_state == domain::DrillState::Completed);
    CHECK(backend_report.timing_warnings.size() == 2);
    const auto& slow = backend_report.timing_warnings.front();
    CHECK(slow.observed_duration == slow.requested_duration);
    CHECK(slow.backend_duration && std::abs(*slow.backend_duration - 0.95) < 1e-6);
    CHECK(!app.requestManualAxialMovement(0));
    CHECK(!app.requestManualAxialMovement(-1.01));
    CHECK(!app.requestManualAxialMovement(NAN));
    CHECK(app.checkRobotStatus().command_error == domain::CommandError::InvalidInput);
    CHECK(app.requestManualAxialMovement(-1));
    CHECK(app.checkRobotStatus().last_error.empty());
    CHECK(!app.requestManualAxialMovement(0.5));
    CHECK(!app.startDrill("sample"));
    CHECK(!app.startCurrentDrill());
    advance(10s, 10s);
    CHECK(app.checkRobotStatus().manual_state == domain::ExecutionState::Succeeded);
    CHECK(!app.saveMovement({.id="user_move", .display_name="Custom"}));

    const auto adjusted = motion.axialPosition();
    CHECK(app.resetDrill());
    CHECK(app.drillState() == domain::DrillState::Resetting);
    CHECK(motion.startedMovements().back() == "en_garde");
    advance(1s, 1s);
    CHECK(app.drillState() == domain::DrillState::Idle);
    CHECK(motion.axialPosition() == adjusted);
    CHECK(app.requestManualRotation(360.0));

    CHECK(app.startCurrentDrill());
    advance(300ms, 300ms);
    CHECK(app.pauseDrill());
    advance(5s, 5s);
    const auto run = app.checkRobotStatus().run_number;
    CHECK(app.resetDrill());
    CHECK(!app.resetDrill() && !app.resumeDrill() && !app.startCurrentDrill());
    CHECK(!app.requestManualAxialMovement(0.1));
    CHECK(std::abs(motion.axialPosition() - adjusted - 0.03) < 1e-9);
    advance(500ms, 500ms);
    CHECK(app.drillState() == domain::DrillState::Resetting);
    advance(400ms, 400ms);
    CHECK(app.drillState() == domain::DrillState::Idle);
    CHECK(app.checkRobotStatus().run_number == run);
    CHECK(std::abs(motion.axialPosition() - adjusted) < 1e-9);
    CHECK(motion.startedMovements().back() == "en_garde");

    CHECK(app.startCurrentDrill());
    advance(750ms, 750ms);
    advance(2s, 2s);
    CHECK(app.drillState() == domain::DrillState::Completed);
    CHECK(std::abs(motion.axialPosition() - adjusted - 0.25) < 1e-9);
    CHECK(app.resetDrill());
    advance(500ms, 500ms);
    advance(3s, 3s);
    CHECK(app.drillState() == domain::DrillState::Idle);
    CHECK(std::abs(motion.axialPosition() - adjusted) < 1e-9);
    CHECK(app.startCurrentDrill());
    CHECK(app.resetDrill());
    app.requestEmergencyStop();
    CHECK(!app.resetDrill());
    advance(5s, 5s);
    CHECK(safe.requested());
    CHECK(app.drillState() == domain::DrillState::EmergencyStopped);
    CHECK(!app.startDrill("sample") && "Emergency stop remains latched");
    CHECK(app.deleteDrill("short_test"));
    CHECK(!app.startCurrentDrill());
    CHECK(app.checkRobotStatus().last_error.find("Select") != std::string::npos);
    CHECK(!app.deleteDrill("short_test"));
    CHECK(app.deleteDrill("sample"));
    CHECK(app.listDrills().empty());
    application::FencingRobotApplication reopened(motion, calibration, data, power, health, safe);
    CHECK(reopened.listDrills().empty());
    CHECK(reopened.listMovements().size() == catalog.size());
    std::cout << "PASS: simulation-only architecture smoke tests\n";
}
