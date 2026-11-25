#pragma once

#include <QJsonObject>
#include <QObject>
#include <QString>

#include <optional>

#include "session.hpp"

class QLocalServer;
class QTimer;

namespace mmod::app::service {

// The pipe name the CLI and its background service use: MMOD_PIPE if set (tests use their own),
// otherwise "mmod-<Windows user>".
QString pipeName();

// The background service: one Session, served over a named pipe only this Windows user can
// open. Requests and replies are single lines of JSON. Shuts down after 30 idle minutes, unless
// it's holding frozen values.
class Server final : public QObject {
    Q_OBJECT

public:
    explicit Server(QObject* parent = nullptr);
    bool listen(const QString& name, QString* error);
    static constexpr int kIdleMinutes = 30;

signals:
    void shutdownRequested();

private:
    QJsonObject handle(const QJsonObject& request);

    QLocalServer* server_ = nullptr;
    Session session_;
    QTimer* idle_ = nullptr;
};

// Talks to the background service, starting it if needed. Blocking; for the CLI and MCP modes.
class Client {
public:
    explicit Client(QString name) : name_(std::move(name)) {}
    // nullopt (and *error) if the service can't be reached or started.
    std::optional<QJsonObject> request(const QJsonObject& request, QString* error, bool startIfNeeded = true);

private:
    bool startService(QString* error);
    QString name_;
};

}  // namespace mmod::app::service
