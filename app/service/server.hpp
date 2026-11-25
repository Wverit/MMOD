#pragma once

#include <QJsonObject>
#include <QObject>
#include <QString>

#include <optional>

#include "session.hpp"

class QLocalServer;
class QTimer;

namespace mmod::app::service {

// The pipe name the CLI and MMOD use: MMOD_PIPE if set (tests use their own), otherwise
// "mmod-<Windows user>".
QString pipeName();

// Who is answering on the pipe right now: "window" (MMOD's window), "service" (the hidden
// background service), or nullopt for nobody.
std::optional<QString> whoIsServing(const QString& name);

// Serves a Session over a named pipe only this Windows user can open. Requests and replies are
// single lines of JSON. With idle shutdown on (the hidden service), it stops after 30 idle minutes
// unless it's holding frozen values.
class Server final : public QObject {
    Q_OBJECT

public:
    Server(Session* session, QObject* parent = nullptr);
    bool listen(const QString& name, QString* error);
    void close();
    bool isListening() const;
    void setIdleShutdown(bool enabled);
    static constexpr int kIdleMinutes = 30;

signals:
    void shutdownRequested();

private:
    QJsonObject handle(const QJsonObject& request);

    Session* session_;
    QLocalServer* server_ = nullptr;
    QTimer* idle_ = nullptr;
};

// Talks to whoever serves the pipe, starting MMOD if nobody does: the MMOD window (so the user
// sees what agents do), or the hidden service when MMOD_HEADLESS is set or MMOD.exe isn't there.
// Blocking; for the CLI and MCP modes.
class Client {
public:
    explicit Client(QString name) : name_(std::move(name)) {}
    // nullopt (and *error) if nothing serves and MMOD couldn't be started.
    // Waits up to `timeoutMs` for the answer (big scans can take a while; pings use a short wait).
    std::optional<QJsonObject> request(const QJsonObject& request, QString* error, bool startIfNeeded = true,
                                       int timeoutMs = 30 * 60 * 1000);

private:
    bool startService(QString* error, bool* window);
    QString name_;
};

}  // namespace mmod::app::service
