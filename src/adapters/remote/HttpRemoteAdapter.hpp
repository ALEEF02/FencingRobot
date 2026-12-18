#pragma once

#include "core/ports/driving/ForDrillOperation.hpp"
#include "core/ports/driving/ForMonitoringRobot.hpp"
#include <QHostAddress>
#include <QStringList>
#include <QTimer>
#include <functional>
#include <memory>

class QHttpServer;
class QHttpServerRequest;
class QHttpServerResponse;

namespace fencing::adapters {

struct RemoteOptions {
    bool enabled{true};
    QHostAddress address{"10.42.0.1"};
    quint16 port{8080};

    QString parse(const QStringList& arguments);
};

class HttpRemoteAdapter final {
public:
    HttpRemoteAdapter(ports::driving::ForDrillOperation& control,
                      ports::driving::ForMonitoringRobot& monitoring,
                      RemoteOptions options, std::function<void(QString)> report);
    ~HttpRemoteAdapter();
    quint16 port() const { return port_; }

private:
    void refreshListener();
    void reportStatus(const QString& message);
    QHttpServerResponse handle(const QHttpServerRequest& request);

    ports::driving::ForDrillOperation& control_;
    ports::driving::ForMonitoringRobot& monitoring_;
    RemoteOptions options_;
    std::function<void(QString)> report_;
    QString status_;
    quint16 port_{};
    std::unique_ptr<QHttpServer> server_;
    QTimer retry_;
};

} // namespace fencing::adapters
