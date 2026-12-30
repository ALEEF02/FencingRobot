#pragma once

#include "core/ports/driven/ForExecutingRobotMotion.hpp"

#include <chrono>
#include <memory>
#include <string>
#include <vector>

namespace fencing::adapters {

struct LeRobotProcessConfig {
    std::string program;
    std::vector<std::string> arguments;
    std::chrono::milliseconds startup_timeout{15000};
    std::chrono::milliseconds preflight_timeout{5000};
    std::chrono::milliseconds heartbeat_timeout{3000};
    std::chrono::milliseconds shutdown_timeout{1000};
};

class LeRobotMotionAdapter final : public ports::driven::ForExecutingRobotMotion {
public:
    explicit LeRobotMotionAdapter(LeRobotProcessConfig config);
    ~LeRobotMotionAdapter() override;

    LeRobotMotionAdapter(const LeRobotMotionAdapter&) = delete;
    LeRobotMotionAdapter& operator=(const LeRobotMotionAdapter&) = delete;

    std::optional<std::string> checkTiming(const std::vector<domain::MotionPlan>& plans) override;
    std::optional<std::string> pollTimingCheck() override;
    domain::ExecutionFeedback pollManualFeedback() override;
    bool start(const domain::MotionPlan& plan) override;
    bool start(const domain::PositioningStep& step) override;
    domain::ExecutionFeedback pollMotionFeedback() override;
    domain::ExecutionFeedback pollPositioningFeedback() override;
    bool pause() override;
    bool resume() override;
    bool cancel() override;
    bool commandManualAxialMovement(double distance_m) override;
    bool returnToOrigin() override;
    bool commandManualRotation(double degrees) override;

    enum class Startup { Pending, Ready, Failed };
    Startup pollStartup();
    std::string startupStage() const;
    std::string diagnostics() const;
    bool processRunning() const;
    bool isReady() const;
    bool isCalibrated() const;
    std::string lastError() const override;

private:
    class Impl;
    std::unique_ptr<Impl> implementation_;
};

} // namespace fencing::adapters
