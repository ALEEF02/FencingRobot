#include "adapters/motion/LeRobotMotionAdapter.hpp"
#include "adapters/calibration/PlaceholderCalibrationAdapters.hpp"
#include "adapters/health/PlaceholderHealthAdapter.hpp"
#include "adapters/persistence/InMemoryRobotDataAdapter.hpp"
#include "adapters/power/PlaceholderPowerAdapter.hpp"
#include "adapters/safety/PlaceholderSafePowerAdapter.hpp"
#include "core/application/FencingRobotApplication.hpp"

#include <QCoreApplication>

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>

#define CHECK(expr) do { if (!(expr)) { \
    std::cerr << "FAIL: " << #expr << " at line " << __LINE__ << "\n"; \
    return EXIT_FAILURE; \
} } while(false)

namespace {

fencing::adapters::LeRobotProcessConfig configFor(
    const std::string& mode = "normal",
    std::chrono::milliseconds heartbeat_timeout = std::chrono::milliseconds(300)) {
    return {
        .program = FENCING_TEST_PYTHON,
        .arguments = {FENCING_FAKE_BRIDGE, "--mode", mode},
        .startup_timeout = std::chrono::milliseconds(1000),
        .preflight_timeout = std::chrono::milliseconds(1000),
        .heartbeat_timeout = heartbeat_timeout,
        .shutdown_timeout = std::chrono::milliseconds(300),
    };
}

fencing::domain::MotionPlan testPlan() {
    return {
        .blade_movement = {.id = "cut_3",
                           .display_name = "Cut 3",
                           .duration_seconds = 1.5},
        .handedness = fencing::domain::Handedness::Right,
    };
}

template <typename Poll>
fencing::domain::ExecutionState waitForTerminal(Poll poll) {
    for (int attempt = 0; attempt < 100; ++attempt) {
        const auto state = poll();
        if (state == fencing::domain::ExecutionState::Succeeded ||
            state == fencing::domain::ExecutionState::Failed) {
            return state;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return fencing::domain::ExecutionState::Running;
}

} // namespace

std::optional<std::string> waitForTiming(fencing::adapters::LeRobotMotionAdapter& adapter) {
    for (int attempt = 0; attempt < 250; ++attempt) {
        if (auto result = adapter.pollTimingCheck()) return result;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return std::nullopt;
}

bool waitForStartup(fencing::adapters::LeRobotMotionAdapter& adapter) {
    while (adapter.pollStartup() == fencing::adapters::LeRobotMotionAdapter::Startup::Pending) {
        QCoreApplication::processEvents();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return adapter.isReady();
}

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    using namespace fencing;

    {
        auto config = configFor("cold-start");
        config.startup_timeout = adapters::LeRobotProcessConfig{}.startup_timeout;
        adapters::LeRobotMotionAdapter adapter(config);
        CHECK(!adapter.isReady());
        CHECK(waitForStartup(adapter));
    }
    {
        auto config = configFor();
        config.arguments.push_back("--enable-hardware");
        adapters::LeRobotMotionAdapter adapter(config);
        CHECK(!waitForStartup(adapter));
        CHECK(adapter.lastError().find("did not enable") != std::string::npos);
    }
    for (const std::string mode : {"early-exit", "bad-start", "timeout", "missing"}) {
        auto config = configFor(mode);
        if (mode == "missing") config.program = "nonexistent-lerobot-launcher";
        adapters::LeRobotMotionAdapter adapter(config);
        CHECK(!waitForStartup(adapter));
        const auto reason = adapter.lastError();
        if (mode == "early-exit") {
            CHECK(reason.find("code 3") != std::string::npos);
            CHECK(reason.find("Permission denied") != std::string::npos);
        } else if (mode == "bad-start") {
            CHECK(reason.find("Malformed JSON") != std::string::npos);
        } else if (mode == "missing") {
            CHECK(reason.find("Unable to start") != std::string::npos);
        } else {
            CHECK(adapter.startupStage() == "Loading LeRobot");
            CHECK(reason.find("within 1 seconds") != std::string::npos);
        }
    }
    {
        adapters::LeRobotMotionAdapter adapter(configFor());
        CHECK(waitForStartup(adapter));
        CHECK(adapter.isReady());
        CHECK(adapter.isCalibrated());
        auto invalid = testPlan();
        invalid.requested_duration_seconds = 0;
        CHECK(!adapter.checkTiming({testPlan(), invalid}));
        CHECK(waitForTiming(adapter) == "Unsupported duration");
        CHECK(!adapter.checkTiming({testPlan()}));
        CHECK(waitForTiming(adapter) == "");
        CHECK(adapter.start(testPlan()));
        CHECK(adapter.start(domain::PositioningStep{0.0, 0.15, 0.5}));
        CHECK(adapter.pollMotion() == domain::ExecutionState::Running);
        CHECK(adapter.pollPositioning() == domain::ExecutionState::Running);
        CHECK(adapter.pause());
        CHECK(adapter.resume());
        CHECK(!adapter.commandManualRotation(45.0));
        const auto motion_result = waitForTerminal([&] { return adapter.pollMotion(); });
        if (motion_result != domain::ExecutionState::Succeeded) {
            std::cerr << "motion error: " << adapter.lastError() << "\n";
        }
        CHECK(motion_result == domain::ExecutionState::Succeeded);
        CHECK(adapter.pollPositioning() == domain::ExecutionState::Running);
        CHECK(waitForTerminal([&] { return adapter.pollPositioning(); }) ==
              domain::ExecutionState::Succeeded);
        CHECK(adapter.pollMotionFeedback().elapsed_seconds == 1.73);
        CHECK(adapter.pollPositioningFeedback().elapsed_seconds == 0.51);
        CHECK(adapter.commandManualAxialMovement(0.25));
        CHECK(!adapter.commandManualAxialMovement(-0.1));
        CHECK(waitForTerminal([&] { return adapter.pollManualFeedback().state; }) ==
              domain::ExecutionState::Succeeded);
        CHECK(adapter.pollManualFeedback().elapsed_seconds == 0.03);
        CHECK(adapter.cancel());
        CHECK(!adapter.pollMotionFeedback().elapsed_seconds);
        CHECK(!adapter.pollPositioningFeedback().elapsed_seconds);
    }

    {
        adapters::LeRobotMotionAdapter adapter(configFor("reject-manual"));
        CHECK(waitForStartup(adapter));
        CHECK(adapter.commandManualAxialMovement(-0.1));
        CHECK(waitForTerminal([&] { return adapter.pollManualFeedback().state; }) ==
              domain::ExecutionState::Failed);
    }
    {
        adapters::LeRobotMotionAdapter adapter(configFor("slow-timing"));
        CHECK(waitForStartup(adapter));
        auto invalid = testPlan();
        invalid.requested_duration_seconds = 0;
        CHECK(!adapter.checkTiming({invalid}));
        CHECK(adapter.cancel());
        CHECK(!adapter.checkTiming({testPlan()}));
        CHECK(waitForTiming(adapter) == "");
    }
    {
        adapters::LeRobotMotionAdapter adapter(configFor("no-timing-reply"));
        CHECK(waitForStartup(adapter));
        CHECK(!adapter.checkTiming({testPlan()}));
        CHECK(waitForTiming(adapter) == "Timed out checking the saved motion durations");
    }
    {
        using namespace std::chrono_literals;
        adapters::LeRobotMotionAdapter adapter(configFor("slow-timing"));
        CHECK(waitForStartup(adapter));
        adapters::SimulatedCalibrationAdapter calibration;
        adapters::InMemoryRobotDataAdapter data;
        adapters::DemoPowerAdapter power;
        adapters::DemoHealthAdapter health;
        adapters::DemoSafePowerAdapter safe;
        application::FencingRobotApplication core(adapter, calibration, data, power, health, safe);
        CHECK(core.configureHandedness(domain::Handedness::Left) && core.calibrateRobot());
        CHECK(core.startDrill("sample"));
        CHECK(core.drillState() == domain::DrillState::Starting);
        core.selectDrill("sample", false);
        CHECK(!core.startCurrentDrill() && !core.requestManualAxialMovement(0.1));
        CHECK(core.cancelDrill());
        std::this_thread::sleep_for(150ms);
        core.tick();
        CHECK(core.drillState() == domain::DrillState::Cancelled);
        CHECK(core.checkRobotStatus().run_number == 0);
        CHECK(core.startCurrentDrill());
        for (int i = 0; i < 100 && core.drillState() == domain::DrillState::Starting; ++i) {
            std::this_thread::sleep_for(5ms);
            core.tick();
        }
        CHECK(core.drillState() == domain::DrillState::Running);
        CHECK(!core.startCurrentDrill());
        CHECK(core.resetDrill());
        CHECK(core.drillState() == domain::DrillState::Resetting);
        for (int i = 0; i < 150 && core.drillState() == domain::DrillState::Resetting; ++i) {
            std::this_thread::sleep_for(5ms);
            core.tick();
        }
        CHECK(core.drillState() == domain::DrillState::Idle);
        CHECK(adapter.pollManualFeedback().state == domain::ExecutionState::Succeeded);
        CHECK(core.startCurrentDrill());
        CHECK(core.resetDrill()); // Cancel an in-flight preflight before its reply arrives.
        for (int i = 0; i < 150 && core.drillState() == domain::DrillState::Resetting; ++i) {
            std::this_thread::sleep_for(5ms);
            core.tick();
        }
        CHECK(core.drillState() == domain::DrillState::Idle);
        CHECK(core.checkRobotStatus().run_number == 1);
        CHECK(adapter.pollManualFeedback().state == domain::ExecutionState::Idle);
        CHECK(core.startCurrentDrill());
        CHECK(core.drillState() == domain::DrillState::Starting);
        core.requestEmergencyStop();
        std::this_thread::sleep_for(150ms);
        core.tick();
        CHECK(core.drillState() == domain::DrillState::EmergencyStopped);
        CHECK(core.checkRobotStatus().run_number == 1);
    }
    for (const std::string mode : {"reject-positioning", "fail-motion"}) {
        adapters::LeRobotMotionAdapter adapter(configFor(mode));
        CHECK(waitForStartup(adapter));
        adapters::SimulatedCalibrationAdapter calibration;
        adapters::InMemoryRobotDataAdapter data;
        adapters::DemoPowerAdapter power;
        adapters::DemoHealthAdapter health;
        adapters::DemoSafePowerAdapter safe;
        application::FencingRobotApplication core(adapter, calibration, data, power, health, safe);
        CHECK(core.configureHandedness(domain::Handedness::Right) && core.calibrateRobot());
        CHECK(core.saveDrill({.id = "diagnostic", .name = "Concurrent lanes",
                              .motion_steps = {{"cut_3", 0.0, 0.5}},
                              .positioning_steps = {{0.0, -0.3, 1.5}}}));
        CHECK(core.startDrill("diagnostic"));
        for (int i = 0; i < 100 && core.drillState() != domain::DrillState::Failed; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            core.tick();
        }
        CHECK(core.drillState() == domain::DrillState::Failed);
        core.tick(); // The orchestrator has cancelled both lanes by now.
        const auto status = core.checkRobotStatus();
        CHECK(status.command_error == domain::CommandError::BackendUnavailable);
        CHECK(status.last_drill_failure && status.last_drill_failure->diagnostic == status.last_error);
        CHECK(!core.pauseDrill());
        CHECK(core.checkRobotStatus().last_error != status.last_error);
        CHECK(core.checkRobotStatus().last_drill_failure->diagnostic == status.last_error);
        if (mode == "reject-positioning") {
            CHECK(status.last_error.find("Positioning step 1 (backward -0.3 m/s") != std::string::npos);
            CHECK(status.last_error.find("duration 1.5 s") != std::string::npos);
            CHECK(status.last_error.find("robot.drive.max_speed=500") != std::string::npos);
        } else {
            CHECK(status.last_error.find("Motion step 1 (cut_3") != std::string::npos);
            CHECK(status.last_error.find("arm did not reach its saved target") != std::string::npos);
            CHECK(status.last_error.find("shoulder_yaw.pos target=30 actual=27.75") != std::string::npos);
            CHECK(core.resetDrill());
            for (int i = 0; i < 100 && core.drillState() == domain::DrillState::Resetting; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                core.tick();
            }
            CHECK(core.drillState() == domain::DrillState::Failed);
            CHECK(core.checkRobotStatus().last_error.find("En Garde failed") != std::string::npos);
            CHECK(core.checkRobotStatus().last_error.find("shoulder_yaw.pos target=30 actual=27.75") != std::string::npos);
            CHECK(adapter.pollManualFeedback().state == domain::ExecutionState::Idle);
        }
    }
    for (const auto* mode : {"legacy", "invalid-elapsed"}) {
        adapters::LeRobotMotionAdapter adapter(configFor(mode));
        CHECK(waitForStartup(adapter));
        CHECK(adapter.start(testPlan()));
        CHECK(waitForTerminal([&] { return adapter.pollMotion(); }) == domain::ExecutionState::Succeeded);
        CHECK(!adapter.pollMotionFeedback().elapsed_seconds);
    }

    {
        adapters::LeRobotMotionAdapter adapter(configFor("stale"));
        CHECK(waitForStartup(adapter));
        CHECK(adapter.start(testPlan()));
        CHECK(adapter.cancel());
        CHECK(adapter.start(testPlan()));
        CHECK(waitForTerminal([&] { return adapter.pollMotion(); }) == domain::ExecutionState::Succeeded);
        CHECK(adapter.pollMotionFeedback().elapsed_seconds == 1.73);
    }

    {
        adapters::LeRobotMotionAdapter adapter(configFor("reject-motion"));
        CHECK(waitForStartup(adapter));
        CHECK(adapter.start(testPlan()));
        CHECK(waitForTerminal([&] { return adapter.pollMotion(); }) ==
              domain::ExecutionState::Failed);
        CHECK(adapter.lastError() == "unknown saved move");
    }

    {
        adapters::LeRobotMotionAdapter adapter(configFor("malformed"));
        CHECK(waitForStartup(adapter));
        CHECK(adapter.start(testPlan()));
        CHECK(waitForTerminal([&] { return adapter.pollMotion(); }) ==
              domain::ExecutionState::Failed);
        CHECK(!adapter.isReady());
        CHECK(adapter.pollMotionFeedback().error == "Malformed JSON from LeRobot bridge");
    }

    {
        adapters::LeRobotMotionAdapter adapter(configFor("exit-on-start"));
        CHECK(waitForStartup(adapter));
        CHECK(adapter.start(testPlan()));
        CHECK(waitForTerminal([&] { return adapter.pollMotion(); }) ==
              domain::ExecutionState::Failed);
        CHECK(adapter.pollMotionFeedback().error.find("process exited") != std::string::npos);
    }

    {
        adapters::LeRobotMotionAdapter adapter(
            configFor("no-heartbeat", std::chrono::milliseconds(60)));
        CHECK(waitForStartup(adapter));
        CHECK(adapter.isReady());
        CHECK(adapter.start(testPlan()));
        std::this_thread::sleep_for(std::chrono::milliseconds(90));
        CHECK(adapter.pollMotion() == domain::ExecutionState::Failed);
        CHECK(adapter.pollMotionFeedback().error == "LeRobot bridge heartbeat timed out");
        CHECK(!adapter.isReady());
    }

    std::cout << "PASS: LeRobot process adapter tests\n";
}
