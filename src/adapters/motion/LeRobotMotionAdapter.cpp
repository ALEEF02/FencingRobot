#include "adapters/motion/LeRobotMotionAdapter.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStringList>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <unordered_map>
#include <utility>

namespace fencing::adapters {
namespace {

constexpr int kProtocolVersion = 1;

enum class Channel { None, Motion, Positioning, Manual, Timing };

struct Lane {
    std::string request_id;
    domain::ExecutionFeedback feedback;
};

domain::ExecutionState parseState(const QString& value) {
    if (value == "idle") return domain::ExecutionState::Idle;
    if (value == "running") return domain::ExecutionState::Running;
    if (value == "succeeded") return domain::ExecutionState::Succeeded;
    return domain::ExecutionState::Failed;
}

QString handednessName(domain::Handedness handedness) {
    if (handedness == domain::Handedness::Left) return "left";
    if (handedness == domain::Handedness::Right) return "right";
    return "unknown";
}

QJsonObject describeMotion(const domain::MotionPlan& plan) {
    return {{"movement_id", QString::fromStdString(plan.blade_movement.id)},
            {"handedness", handednessName(plan.handedness)},
            {"default_duration_s", plan.blade_movement.duration_seconds},
            {"requested_duration_s", plan.requested_duration_seconds}};
}

} // namespace

class LeRobotMotionAdapter::Impl {
public:
    explicit Impl(LeRobotProcessConfig config) : config_(std::move(config)) {
        QObject::connect(&process_, &QProcess::readyReadStandardError, &process_, [this] {
            const auto bytes = process_.readAllStandardError();
            std::fwrite(bytes.constData(), 1, bytes.size(), stderr);
            diagnostics_.append(bytes);
            constexpr int limit = 16384;
            if (diagnostics_.size() > limit) diagnostics_.remove(0, diagnostics_.size() - limit);
        });
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert("PYTHONUNBUFFERED", "1");
        process_.setProcessEnvironment(environment);

        QStringList arguments;
        for (const auto& argument : config_.arguments) {
            arguments.push_back(QString::fromStdString(argument));
        }
        require_hardware_ = arguments.contains("--enable-hardware");
        startup_deadline_ = Clock::now() + config_.startup_timeout;
        process_.start(QString::fromStdString(config_.program), arguments,
                       QIODevice::ReadWrite | QIODevice::Text);
    }

    Startup pollStartup() {
        if (startup_ != Startup::Pending) return startup_;
        if (process_.state() != QProcess::Starting) drainMessages();
        if (!error_.empty()) {
            startup_ = Startup::Failed;
        } else if (process_.state() == QProcess::NotRunning) {
            if (process_.error() == QProcess::FailedToStart) {
                setError("Unable to start " + config_.program + ": " + process_.errorString().toStdString());
            } else {
                const auto reason = diagnostics_.trimmed().split('\n').last().trimmed();
                setError("LeRobot bridge exited (code " + std::to_string(process_.exitCode()) + ")" +
                         (reason.isEmpty() ? std::string{} : ": " + reason.toStdString()));
            }
            startup_ = Startup::Failed;
        } else if (ready_) {
            stage_ = "Ready";
            startup_ = Startup::Ready;
        } else if (Clock::now() >= startup_deadline_) {
            setError("LeRobot did not report ready within " +
                     QString::number(config_.startup_timeout.count() / 1000.0).toStdString() + " seconds.");
            startup_ = Startup::Failed;
        }
        if (startup_ == Startup::Failed) ready_ = false;
        return startup_;
    }
    std::string stage() const { return stage_; }
    std::string diagnostics() const { return diagnostics_.toStdString(); }
    bool processRunning() const { return process_.state() != QProcess::NotRunning; }

    ~Impl() {
        if (process_.state() == QProcess::NotRunning) return;
        QJsonObject shutdown{{"op", "shutdown"}};
        writeMessage(shutdown, Channel::None, false);
        process_.waitForBytesWritten(200);
        if (process_.waitForFinished(clampedMilliseconds(config_.shutdown_timeout))) return;
        process_.terminate();
        if (process_.waitForFinished(500)) return;
        process_.kill();
        process_.waitForFinished(500);
    }

    std::optional<std::string> checkTiming(const std::vector<domain::MotionPlan>& plans) {
        refreshHealth();
        if (!healthy()) return "LeRobot bridge is unavailable";
        if (!timing_id_.empty()) return "A timing check is already pending";
        QJsonArray steps;
        for (const auto& plan : plans) steps.append(describeMotion(plan));
        timing_reply_.reset();
        pending_origin_ = {};
        timing_id_ = std::to_string(next_request_id_);
        if (!writeMessage({{"op", "check_timing"}, {"steps", steps}}, Channel::Timing)) {
            timing_id_.clear();
            return error_;
        }
        timing_deadline_ = Clock::now() + config_.preflight_timeout;
        return std::nullopt;
    }

    std::optional<std::string> pollTimingCheck() {
        refreshHealth();
        if (timing_id_.empty()) return "No pending timing check";
        if (healthy() && !timing_reply_ && Clock::now() < timing_deadline_) return std::nullopt;
        pending_.erase(timing_id_);
        timing_id_.clear();
        if (!healthy()) return error_;
        if (timing_reply_) {
            // Only commit the origin when the application consumes a successful preflight.
            if (timing_reply_->empty()) origin_ = pending_origin_;
            return *timing_reply_;
        }
        return "Timed out checking the saved motion durations";
    }

    bool startMotion(const domain::MotionPlan& plan) {
        refreshHealth();
        if (!healthy()) return false;
        if (motion_.feedback.state == domain::ExecutionState::Running) {
            setError("LeRobot motion channel is already running");
            return false;
        }
        if (plan.blade_movement.id.empty() ||
            !std::isfinite(plan.requested_duration_seconds) || plan.requested_duration_seconds <= 0 ||
            !std::isfinite(plan.blade_movement.duration_seconds) ||
            plan.blade_movement.duration_seconds <= 0.0 ||
            plan.handedness == domain::Handedness::Unknown) {
            setError("Invalid movement ID, duration or handedness");
            return false;
        }
        auto request = describeMotion(plan);
        request.insert("op", "start_motion");
        return writeMessage(request, Channel::Motion);
    }

    bool startPositioning(const domain::PositioningStep& step) {
        refreshHealth();
        if (!healthy()) return false;
        if (positioning_.feedback.state == domain::ExecutionState::Running) {
            setError("LeRobot positioning channel is already running");
            return false;
        }
        if (!std::isfinite(step.speed_mps) || step.speed_mps == 0.0 ||
            !std::isfinite(step.duration_seconds) || step.duration_seconds <= 0.0) {
            setError("Invalid positioning speed or duration");
            return false;
        }
        QJsonObject request{
            {"op", "start_positioning"},
            {"speed_mps", step.speed_mps},
            {"duration_s", step.duration_seconds},
        };
        return writeMessage(request, Channel::Positioning);
    }

    domain::ExecutionFeedback poll(Channel channel) {
        refreshHealth();
        return laneFor(channel).feedback;
    }

    bool simpleCommand(const char* operation) {
        refreshHealth();
        if (!healthy()) return false;
        return writeMessage({{"op", operation}}, Channel::None);
    }

    bool cancel() {
        pending_.erase(timing_id_);
        timing_id_.clear();
        if (!simpleCommand("cancel")) return false;
        motion_ = {};
        positioning_ = {};
        manual_ = {};
        return true;
    }

    bool manualAxial(double distance_m) {
        refreshHealth();
        if (!healthy() || !std::isfinite(distance_m) || distance_m == 0.0 ||
            manual_.feedback.state == domain::ExecutionState::Running) return false;
        return writeMessage({{"op", "manual_axial"}, {"distance_m", distance_m}},
                            Channel::Manual);
    }

    bool returnToOrigin() {
        refreshHealth();
        if (!healthy()) return false;
        if (origin_.isEmpty()) {
            setError("LeRobot bridge supplied no drill origin");
            return false;
        }
        return writeMessage({{"op", "return_to_origin"}, {"origin", origin_}}, Channel::Manual);
    }

    bool ready() const { return ready_; }
    bool calibrated() const { return calibrated_; }
    const std::string& error() const { return error_; }
    void unsupportedRotation() { setError("Manual rotation is not supported by this adapter"); }

private:
    using Clock = std::chrono::steady_clock;

    Lane& laneFor(Channel channel) {
        if (channel == Channel::Manual) return manual_;
        return channel == Channel::Motion ? motion_ : positioning_;
    }

    static int clampedMilliseconds(std::chrono::milliseconds duration) {
        return static_cast<int>(std::clamp<long long>(duration.count(), 0, 2147483647));
    }

    bool healthy() const {
        return ready_ && process_.state() != QProcess::NotRunning;
    }

    void refreshHealth() {
        drainMessages();
        if (process_.state() == QProcess::NotRunning) {
            failActive("LeRobot bridge process exited (code " + std::to_string(process_.exitCode()) + ")");
            ready_ = false;
            return;
        }
        if (ready_ && Clock::now() - last_heartbeat_ > config_.heartbeat_timeout) {
            failActive("LeRobot bridge heartbeat timed out");
            ready_ = false;
            process_.terminate();
        }
    }

    bool writeMessage(QJsonObject request, Channel channel,
                      bool require_ready = true) {
        if (require_ready && !healthy()) return false;
        if (process_.state() == QProcess::NotRunning) return false;

        const std::string request_id = std::to_string(next_request_id_++);
        request.insert("protocol", kProtocolVersion);
        request.insert("request_id", QString::fromStdString(request_id));
        const QByteArray payload = QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n';
        if (process_.write(payload) != payload.size()) {
            setError("Unable to write to LeRobot bridge");
            return false;
        }
        if (channel == Channel::Motion || channel == Channel::Positioning || channel == Channel::Manual) {
            auto& lane = laneFor(channel);
            lane = {request_id, {domain::ExecutionState::Running, {}}};
        }
        pending_[request_id] = channel;
        return true;
    }

    void drainMessages() {
        // Also drain pending bytes when polled outside the UI event loop.
        process_.waitForReadyRead(0);
        while (process_.canReadLine()) {
            const QByteArray line = process_.readLine().trimmed();
            if (line.isEmpty()) continue;
            QJsonParseError parse_error;
            const QJsonDocument document = QJsonDocument::fromJson(line, &parse_error);
            if (parse_error.error != QJsonParseError::NoError || !document.isObject()) {
                failActive("Malformed JSON from LeRobot bridge");
                ready_ = false;
                continue;
            }
            handleMessage(document.object());
        }
    }

    void handleMessage(const QJsonObject& message) {
        if (startup_ == Startup::Pending && !error_.empty()) return;
        if (message.value("protocol").toInt() != kProtocolVersion) {
            failActive("Unsupported LeRobot bridge protocol version");
            ready_ = false;
            return;
        }
        const QString type = message.value("type").toString();
        if (type == "startup") {
            stage_ = message.value("stage").toString().toStdString();
            return;
        }
        if (type == "ready") {
            calibrated_ = message.value("calibrated").toBool();
            if (require_hardware_ && (!calibrated_ || !message.value("hardware_enabled").toBool())) {
                setError(calibrated_ ? "LeRobot did not enable the requested hardware"
                                     : "No valid arm calibration was found");
                return;
            }
            ready_ = true;
            error_.clear();
            last_heartbeat_ = Clock::now();
            return;
        }
        if (type == "heartbeat") {
            last_heartbeat_ = Clock::now();
            return;
        }
        if (type == "state") {
            const QString channel = message.value("channel").toString();
            const auto state = parseState(message.value("state").toString());
            if (channel == "motion" || channel == "positioning" || channel == "manual") {
                auto& lane = channel == "manual" ? manual_ : (channel == "motion" ? motion_ : positioning_);
                const auto id = message.value("request_id");
                if (channel == "manual" && lane.request_id.empty()) return;
                if (!id.isUndefined() && (lane.request_id.empty() || id.toString().toStdString() != lane.request_id))
                    return;
                domain::ExecutionFeedback feedback{state, {}};
                if (state == domain::ExecutionState::Failed) {
                    feedback.error = message.value("error").toString("LeRobot operation failed").toStdString();
                    setError(feedback.error);
                }
                const auto elapsed = message.value("elapsed_s");
                if ((state == domain::ExecutionState::Succeeded || state == domain::ExecutionState::Failed) &&
                    id.isString() && elapsed.isDouble() && std::isfinite(elapsed.toDouble()) &&
                    elapsed.toDouble() >= 0.0) {
                    feedback.elapsed_seconds = elapsed.toDouble();
                }
                lane.feedback = feedback;
            }
            return;
        }
        if (type != "response") return;

        const std::string id = message.value("request_id").toString().toStdString();
        const auto pending = pending_.find(id);
        if (pending == pending_.end()) return;
        const Channel channel = pending->second;
        pending_.erase(pending);
        if (channel == Channel::Timing) {
            pending_origin_ = message.value("origin").toObject();
            timing_reply_ = message.value("accepted").toBool() ? std::string{} :
                message.value("error").toString("Motion timing check failed").toStdString();
            return;
        }
        if (message.value("accepted").toBool()) return;

        const std::string reason =
            message.value("error").toString("LeRobot bridge rejected command").toStdString();
        if (channel == Channel::Motion || channel == Channel::Positioning || channel == Channel::Manual) {
            auto& lane = laneFor(channel);
            if (lane.request_id != id) return;
            lane.feedback = {domain::ExecutionState::Failed, {}, "LeRobot rejected command: " + reason};
        }
        setError(reason);
    }

    void failActive(std::string reason) {
        for (auto* lane : {&motion_, &positioning_, &manual_}) {
            if (lane->feedback.state == domain::ExecutionState::Running)
                lane->feedback = {domain::ExecutionState::Failed, {}, reason};
        }
        setError(std::move(reason));
    }

    void setError(std::string reason) { error_ = std::move(reason); }

    LeRobotProcessConfig config_;
    Startup startup_{Startup::Pending};
    Clock::time_point startup_deadline_{};
    bool require_hardware_{};
    std::string stage_{"Starting Python environment"};
    QByteArray diagnostics_;
    QProcess process_;
    bool ready_{};
    bool calibrated_{};
    Lane motion_;
    Lane positioning_;
    Lane manual_;
    std::uint64_t next_request_id_{1};
    std::unordered_map<std::string, Channel> pending_;
    Clock::time_point last_heartbeat_{Clock::now()};
    std::optional<std::string> timing_reply_;
    QJsonObject pending_origin_;
    QJsonObject origin_;
    std::string timing_id_;
    Clock::time_point timing_deadline_{};
    std::string error_;
};

LeRobotMotionAdapter::LeRobotMotionAdapter(LeRobotProcessConfig config)
    : implementation_(std::make_unique<Impl>(std::move(config))) {}

LeRobotMotionAdapter::~LeRobotMotionAdapter() = default;

std::optional<std::string> LeRobotMotionAdapter::checkTiming(const std::vector<domain::MotionPlan>& plans) {
    return implementation_->checkTiming(plans);
}

std::optional<std::string> LeRobotMotionAdapter::pollTimingCheck() {
    return implementation_->pollTimingCheck();
}

domain::ExecutionFeedback LeRobotMotionAdapter::pollManualFeedback() {
    return implementation_->poll(Channel::Manual);
}

bool LeRobotMotionAdapter::start(const domain::MotionPlan& plan) {
    return implementation_->startMotion(plan);
}

bool LeRobotMotionAdapter::start(const domain::PositioningStep& step) {
    return implementation_->startPositioning(step);
}

domain::ExecutionFeedback LeRobotMotionAdapter::pollMotionFeedback() {
    return implementation_->poll(Channel::Motion);
}

domain::ExecutionFeedback LeRobotMotionAdapter::pollPositioningFeedback() {
    return implementation_->poll(Channel::Positioning);
}

bool LeRobotMotionAdapter::pause() { return implementation_->simpleCommand("pause"); }
bool LeRobotMotionAdapter::resume() { return implementation_->simpleCommand("resume"); }
bool LeRobotMotionAdapter::cancel() { return implementation_->cancel(); }

bool LeRobotMotionAdapter::commandManualAxialMovement(double distance_m) {
    return implementation_->manualAxial(distance_m);
}

bool LeRobotMotionAdapter::returnToOrigin() {
    return implementation_->returnToOrigin();
}

bool LeRobotMotionAdapter::commandManualRotation(double) {
    implementation_->unsupportedRotation();
    return false;
}

LeRobotMotionAdapter::Startup LeRobotMotionAdapter::pollStartup() { return implementation_->pollStartup(); }
std::string LeRobotMotionAdapter::startupStage() const { return implementation_->stage(); }
std::string LeRobotMotionAdapter::diagnostics() const { return implementation_->diagnostics(); }
bool LeRobotMotionAdapter::processRunning() const { return implementation_->processRunning(); }
bool LeRobotMotionAdapter::isReady() const { return implementation_->ready(); }
bool LeRobotMotionAdapter::isCalibrated() const { return implementation_->calibrated(); }
std::string LeRobotMotionAdapter::lastError() const { return implementation_->error(); }

} // namespace fencing::adapters
