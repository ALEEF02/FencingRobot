#include "adapters/remote/HttpRemoteAdapter.hpp"
#include <QHttpServer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkInterface>
#include <QTcpServer>
#include <utility>

namespace fencing::adapters {
namespace {
using Code = QHttpServerResponder::StatusCode;
using Method = QHttpServerRequest::Method;

QHttpServerResponse json(const QJsonObject& body, Code code = Code::Ok) {
    QHttpServerResponse response(body, code);
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    auto headers = response.headers();
    headers.append("Cache-Control", "no-store");
    response.setHeaders(std::move(headers));
#else
    response.setHeader("Cache-Control", "no-store");
#endif
    return response;
}

QHttpServerResponse error(Code code, const QString& name, const QString& message) {
    return json({{"accepted", false}, {"error", name}, {"message", message}}, code);
}

QJsonObject state(const domain::RobotStatus& status) {
    return {{"drill_state", domain::toString(status.drill_state)},
            {"run_number", static_cast<qint64>(status.run_number)},
            {"manual_state", domain::toString(status.manual_state)}};
}

QHttpServerResponse commandResult(bool accepted, const domain::RobotStatus& status) {
    auto result = state(status);
    result.insert("accepted", accepted);
    if (accepted) {
        const bool pending = status.drill_state == domain::DrillState::Starting ||
                             status.drill_state == domain::DrillState::Resetting ||
                             status.manual_state == domain::ExecutionState::Running;
        return json(result, pending ? Code::Accepted : Code::Ok);
    }
    result.insert("message", QString::fromStdString(status.last_error));
    if (status.command_error == domain::CommandError::InvalidInput) {
        result.insert("error", "invalid_input");
        return json(result, Code::BadRequest);
    }
    if (status.command_error == domain::CommandError::BackendUnavailable) {
        result.insert("error", "backend_unavailable");
        return json(result, Code::ServiceUnavailable);
    }
    result.insert("error", "invalid_state");
    return json(result, Code::Conflict);
}
} // namespace

QString RemoteOptions::parse(const QStringList& arguments) {
    for (const QString& arg : arguments) {
        if (arg == "--disable-remote") {
            enabled = false;
        } else if (arg.startsWith("--remote-address=")) {
            const QString value = arg.section('=', 1);
            if (!address.setAddress(value) || address.protocol() != QAbstractSocket::IPv4Protocol ||
                address == QHostAddress::AnyIPv4 || address == QHostAddress::Broadcast ||
                address.isMulticast() || address.toString() != value)
                return "Use --remote-address=<specific IPv4 address>.";
        } else if (arg.startsWith("--remote-port=")) {
            bool valid = false;
            const auto value = arg.section('=', 1);
            port = value.toUShort(&valid);
            if (!valid || !port || value != QString::number(port))
                return "Use --remote-port=<1-65535>.";
        } else if (arg.startsWith("--remote") || arg.startsWith("--disable-remote")) {
            return "Expected --disable-remote, --remote-address=<IPv4> or --remote-port=<port>.";
        }
    }
    return {};
}

HttpRemoteAdapter::HttpRemoteAdapter(ports::driving::ForDrillOperation& control,
                                     ports::driving::ForMonitoringRobot& monitoring,
                                     RemoteOptions options, std::function<void(QString)> report)
    : control_(control), monitoring_(monitoring), options_(std::move(options)),
      report_(std::move(report)) {
    if (!options_.enabled) {
        reportStatus("Disabled");
        return;
    }
    QObject::connect(&retry_, &QTimer::timeout, &retry_, [this] { refreshListener(); });
    retry_.start(5000);
    refreshListener();
}

HttpRemoteAdapter::~HttpRemoteAdapter() = default;

void HttpRemoteAdapter::reportStatus(const QString& message) {
    if (message == status_) return;
    status_ = message;
    qInfo().noquote() << "Remote API:" << message;
    report_(message);
}

void HttpRemoteAdapter::refreshListener() {
    const QString address = options_.address.toString();
    if (!QNetworkInterface::allAddresses().contains(options_.address)) {
        server_.reset();
        port_ = 0;
        reportStatus(QString("Waiting for %1:%2").arg(address).arg(options_.port));
        return;
    }
    if (server_) return;

    auto server = std::make_unique<QHttpServer>();
    auto* listener = new QTcpServer(server.get());
    if (!listener->listen(options_.address, options_.port)) {
        reportStatus(QString("Cannot listen on %1:%2 — %3").arg(address).arg(options_.port)
                     .arg(listener->errorString()));
        return;
    }
    for (const auto* path : {"status", "drill/start", "drill/pause", "drill/resume", "drill/reset",
                             "manual/axial", "emergency-stop"}) {
        server->route(QString("/api/v1/") + path, [this](const QHttpServerRequest& request) {
            return handle(request);
        });
    }
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    server->setMissingHandler(server.get(), [](const QHttpServerRequest&, QHttpServerResponder& responder) {
#else
    server->setMissingHandler([](const QHttpServerRequest&, QHttpServerResponder&& responder) {
#endif
        responder.write(QJsonDocument(QJsonObject{{"accepted", false}, {"error", "not_found"},
                                                  {"message", "Unknown endpoint"}}), Code::NotFound);
    });
    server->bind(listener);
    port_ = listener->serverPort();
    server_ = std::move(server);
    reportStatus(QString("http://%1:%2").arg(address).arg(port_));
}

QHttpServerResponse HttpRemoteAdapter::handle(const QHttpServerRequest& request) {
    QByteArray host = options_.address.toString().toLatin1();
    if (port_ != 80) host += ":" + QByteArray::number(port_);
    const auto origin = request.value("Origin");
    if (request.value("Host") != host || (!origin.isEmpty() && origin != "http://" + host))
        return error(Code::Forbidden, "forbidden", "Use the configured remote address and same origin");

    const auto path = request.url().path();
    if (path == "/api/v1/status") {
        if (request.method() != Method::Get)
            return error(Code::MethodNotAllowed, "method_not_allowed", "Use GET");
        const auto status = monitoring_.checkRobotStatus();
        auto result = state(status);
        result.insert("calibrated", status.configuration.calibrated);
        const auto hand = status.configuration.handedness;
        result.insert("handedness", hand == domain::Handedness::Left ? "Left" :
                                    hand == domain::Handedness::Right ? "Right" : "Unknown");
        result.insert("healthy", status.health.healthy);
        result.insert("last_error", QString::fromStdString(status.last_error));
        return json(result);
    }
    if (request.method() != Method::Post)
        return error(Code::MethodNotAllowed, "method_not_allowed", "Use POST");
    if (request.value("Content-Type").split(';').first().trimmed().toLower() != "application/json" ||
        request.body().size() > 1024 || !request.query().isEmpty())
        return error(Code::BadRequest, "invalid_request", "Send a JSON object up to 1024 bytes without query parameters");
    const auto document = QJsonDocument::fromJson(request.body());
    if (!document.isObject())
        return error(Code::BadRequest, "invalid_json", "Expected a JSON object");

    const auto body = document.object();
    bool accepted = false;
    if (path == "/api/v1/manual/axial") {
        if (body.size() != 1 || !body.value("distance_m").isDouble())
            return error(Code::BadRequest, "invalid_input", "Expected a numeric distance_m");
        accepted = control_.requestManualAxialMovement(body.value("distance_m").toDouble());
    } else {
        if (!body.isEmpty())
            return error(Code::BadRequest, "invalid_input", "Expected an empty JSON object");
        if (path == "/api/v1/drill/pause") accepted = control_.pauseDrill();
        else if (path == "/api/v1/drill/resume") accepted = control_.resumeDrill();
        else if (path == "/api/v1/drill/start") accepted = control_.startCurrentDrill();
        else if (path == "/api/v1/drill/reset") accepted = control_.resetDrill();
        else if (path == "/api/v1/emergency-stop") {
            control_.requestEmergencyStop();
            accepted = true;
        }
    }
    return commandResult(accepted, monitoring_.checkRobotStatus());
}

} // namespace fencing::adapters
