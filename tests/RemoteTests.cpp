#include "adapters/calibration/PlaceholderCalibrationAdapters.hpp"
#include "adapters/health/PlaceholderHealthAdapter.hpp"
#include "adapters/motion/SimulatedMotionAdapter.hpp"
#include "adapters/motion/UnimplementedMotionAdapters.hpp"
#include "adapters/persistence/InMemoryRobotDataAdapter.hpp"
#include "adapters/power/PlaceholderPowerAdapter.hpp"
#include "adapters/remote/HttpRemoteAdapter.hpp"
#include "adapters/safety/PlaceholderSafePowerAdapter.hpp"
#include "core/application/FencingRobotApplication.hpp"
#include <QCoreApplication>
#include <QEventLoop>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QTcpServer>
#include <iostream>

#define CHECK(expr) do { if (!(expr)) { \
    std::cerr << "FAIL: " << #expr << " at line " << __LINE__ << "\n"; \
    return 1; \
} } while(false)

namespace {
struct Response {
    int code;
    QJsonObject body;
};

Response receive(QNetworkReply* reply) {
    if (!reply->isFinished()) {
        QEventLoop loop;
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        loop.exec();
    }
    const auto code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const auto body = QJsonDocument::fromJson(reply->readAll()).object();
    reply->deleteLater();
    if (body.isEmpty()) qWarning() << code << reply->errorString();
    return {code, body};
}
} // namespace

int main(int argc, char** argv) {
    using namespace fencing;
    using namespace std::chrono_literals;
    QCoreApplication application(argc, argv);
    auto time = std::chrono::steady_clock::time_point{};
    adapters::SimulatedMotionAdapter motion([&] { return time; });
    adapters::SimulatedCalibrationAdapter calibration;
    adapters::InMemoryRobotDataAdapter data;
    adapters::DemoPowerAdapter power;
    adapters::DemoHealthAdapter health;
    adapters::DemoSafePowerAdapter safe;
    application::FencingRobotApplication core(motion, calibration, data, power, health, safe,
                                             [&] { return time; });
    adapters::RemoteOptions options;
    CHECK(options.enabled && options.port == 8080 && options.address.toString() == "10.42.0.1");
    for (const auto* invalid : {"--remote-port=0", "--remote-port=65536", "--remote-port=x",
                                "--remote-address=0.0.0.0", "--remote-address=::", "--remote-address=bad"})
        CHECK(!adapters::RemoteOptions{}.parse({invalid}).isEmpty());
    QString status;
    const auto report = [&](const QString& text) { status = text; };
    {
        auto disabled = options;
        CHECK(disabled.parse({"--disable-remote"}).isEmpty());
        adapters::HttpRemoteAdapter off(core, core, disabled, report);
        CHECK(!off.port() && status == "Disabled");
        auto missing = options;
        CHECK(missing.parse({"--remote-address=192.0.2.231"}).isEmpty());
        adapters::HttpRemoteAdapter unavailable(core, core, missing, report);
        CHECK(!unavailable.port() && status.contains("Waiting"));
    }
    QTcpServer occupied;
    CHECK(occupied.listen(QHostAddress::LocalHost, 0));
    const auto port = occupied.serverPort();
    CHECK(options.parse({"--remote-address=127.0.0.1", QString("--remote-port=%1").arg(port)}).isEmpty());
    QNetworkAccessManager client;
    client.setProxy(QNetworkProxy::NoProxy);
    client.setTransferTimeout(2000);
    const auto url = [&](const QString& path) {
        return QUrl(QString("http://127.0.0.1:%1/api/v1/").arg(port) + path);
    };
    const auto send = [&](QString path, QByteArray body = "{}", QByteArray origin = {}) {
        QNetworkRequest request(url(path));
        request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
        if (!origin.isEmpty()) request.setRawHeader("Origin", origin);
        return client.post(request, body);
    };
    const auto post = [&](QString path, QByteArray body = "{}") { return receive(send(path, body)); };
    const auto get = [&](QString path) { return receive(client.get(QNetworkRequest(url(path)))); };

    {
        adapters::HttpRemoteAdapter remote(core, core, options, report);
        CHECK(!remote.port() && status.contains("Cannot listen"));
        occupied.close();
        QEventLoop retry;
        QTimer::singleShot(5600, Qt::PreciseTimer, &retry, &QEventLoop::quit);
        retry.exec();
        CHECK(remote.port() == port && status.contains("http://127.0.0.1"));
        CHECK(get("status").body["drill_state"] == "Idle");
        CHECK(post("status").code == 405);
        CHECK(get("drill/start").code == 405);
        CHECK(post("drill/restart").code == 404);
        CHECK(post("drill/start").code == 409);
        CHECK(post("drill/reset").code == 409);
        CHECK(post("drill/pause").body["error"] == "invalid_state");
        CHECK(post("drill/resume", "{").code == 400);
        CHECK(post("drill/start", R"({"unexpected":1})").code == 400);
        CHECK(receive(send("emergency-stop", "{}", "https://other.example")).code == 403);
        CHECK(!safe.requested());
        for (const auto* bad : {"{}", "[]", R"({"distance_m":0})", R"({"distance_m":1.1})",
                                R"({"distance_m":"0.1"})", R"({"distance_m":0.1,"speed":1})"})
            CHECK(post("manual/axial", bad).code == 400);

        CHECK(core.configureHandedness(domain::Handedness::Left));
        CHECK(core.calibrateRobot());
        core.selectDrill("sample", true);
        CHECK(post("drill/start").code == 409);
        core.selectDrill("sample", false);
        core.setShutdownPending(true);
        CHECK(post("drill/start").code == 409);
        CHECK(post("drill/reset").code == 409);
        CHECK(post("manual/axial", R"({"distance_m":0.1})").code == 409);
        CHECK(get("status").body["drill_state"] == "Idle");
        core.setShutdownPending(false);
        CHECK(post("drill/start").body["run_number"] == 1);
        CHECK(post("drill/start").code == 409);
        auto* first = send("drill/pause");
        auto* second = send("drill/pause");
        const auto a = receive(first);
        const auto b = receive(second);
        CHECK((a.code == 200 && b.code == 409) || (a.code == 409 && b.code == 200));
        CHECK(core.drillState() == domain::DrillState::Paused);
        CHECK(post("drill/start").code == 409);
        CHECK(post("manual/axial", R"({"distance_m":0.1})").code == 409);
        core.setShutdownPending(true);
        CHECK(post("drill/resume").code == 409);
        core.setShutdownPending(false);
        CHECK(post("drill/resume").body["drill_state"] == "Running");
        CHECK(get("status").body["last_error"] == "");
        CHECK(post("drill/reset").code == 202);
        CHECK(get("status").body["drill_state"] == "Resetting");
        CHECK(post("drill/start").code == 409);
        time += 1s;
        core.tick();
        core.tick();
        CHECK(get("status").body["drill_state"] == "Idle");
        CHECK(post("drill/start").body["run_number"] == 2);
        CHECK(core.cancelDrill());
        CHECK(post("drill/start").body["run_number"] == 3);
        CHECK(core.cancelDrill());
        for (const auto* distance : {R"({"distance_m":0.1})", R"({"distance_m":-0.1})"}) {
            CHECK(post("manual/axial", distance).code == 202);
            CHECK(get("status").body["manual_state"] == "Running");
            CHECK(!core.startDrill("sample"));
            CHECK(post("drill/start").code == 409);
            CHECK(post("manual/axial", distance).code == 409);
            time += 1s;
            core.tick();
            CHECK(get("status").body["manual_state"] == "Succeeded");
        }
        CHECK(post("drill/start").code == 200);
        core.setShutdownPending(true);
        CHECK(post("emergency-stop").body["drill_state"] == "EmergencyStopped");
        core.setShutdownPending(false);
        CHECK(post("emergency-stop").code == 200 && safe.requested());
        CHECK(post("drill/start").code == 409);
        CHECK(post("drill/reset").code == 409);
        CHECK(post("manual/axial", R"({"distance_m":0.1})").code == 409);
    }
    adapters::ROS2MotionAdapter placeholder;
    application::FencingRobotApplication unsupported(placeholder, calibration, data, power, health, safe);
    adapters::HttpRemoteAdapter rebound(unsupported, unsupported, options, report);
    CHECK(rebound.port() == port);
    CHECK(post("manual/axial", R"({"distance_m":0.1})").code == 503);
    std::cout << "PASS: HTTP remote control and lifecycle\n";
}
