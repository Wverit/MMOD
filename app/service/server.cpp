#include "server.hpp"

#include <windows.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcess>
#include <QRegularExpression>
#include <QThread>
#include <QTimer>

namespace mmod::app::service {

QString pipeName() {
    const QString overridden = qEnvironmentVariable("MMOD_PIPE");
    if (!overridden.isEmpty()) return overridden;
    QString user = qEnvironmentVariable("USERNAME", QStringLiteral("user"));
    user.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_.-]")), QStringLiteral("_"));
    return QStringLiteral("mmod-") + user;
}

// ---- Server ---------------------------------------------------------------------------------

Server::Server(QObject* parent) : QObject(parent) {
    idle_ = new QTimer(this);
    idle_->setInterval(kIdleMinutes * 60 * 1000);
    connect(idle_, &QTimer::timeout, this, [this] {
        if (session_.hasFrozenValues()) return;  // freezes need us; keep holding them
        emit shutdownRequested();
    });
}

bool Server::listen(const QString& name, QString* error) {
    server_ = new QLocalServer(this);
    server_->setSocketOptions(QLocalServer::UserAccessOption);  // only this Windows user
    if (!server_->listen(name)) {
        *error = server_->errorString();
        return false;
    }
    idle_->start();
    connect(server_, &QLocalServer::newConnection, this, [this] {
        while (QLocalSocket* socket = server_->nextPendingConnection()) {
            connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
            connect(socket, &QLocalSocket::readyRead, this, [this, socket] {
                while (socket->canReadLine()) {
                    const QJsonObject request = QJsonDocument::fromJson(socket->readLine()).object();
                    idle_->start();
                    const QJsonObject reply = handle(request);
                    socket->write(QJsonDocument(reply).toJson(QJsonDocument::Compact) + '\n');
                    socket->flush();
                    if (request.value("cmd").toString() == QLatin1String("shutdown")) {
                        socket->waitForBytesWritten(1000);
                        emit shutdownRequested();
                    }
                }
            });
        }
    });
    return true;
}

QJsonObject Server::handle(const QJsonObject& request) {
    const QString cmd = request.value("cmd").toString();
    if (cmd == QLatin1String("ping")) {
        return {{"ok", true}, {"result", "MMOD service is running."}, {"is_error", false},
                {"version", QCoreApplication::applicationVersion()}};
    }
    if (cmd == QLatin1String("shutdown")) {
        return {{"ok", true}, {"result", "MMOD service stopped."}, {"is_error", false}};
    }
    if (!request.contains("tool")) return {{"ok", false}, {"result", "Bad request."}, {"is_error", true}};
    return session_.handle(request);
}

// ---- Client ---------------------------------------------------------------------------------

bool Client::startService(QString* error) {
    // Start ourselves in "daemon" mode: no window, and outside the caller's job object when
    // allowed, so the service outlives the command (agents often run each command in a job).
    for (const bool breakaway : {true, false}) {
        QProcess process;
        process.setProgram(QCoreApplication::applicationFilePath());
        process.setArguments({QStringLiteral("daemon")});
        process.setCreateProcessArgumentsModifier([breakaway](QProcess::CreateProcessArguments* args) {
            args->flags |= CREATE_NO_WINDOW;
            if (breakaway) args->flags |= CREATE_BREAKAWAY_FROM_JOB;
        });
        if (process.startDetached()) return true;
    }
    *error = QStringLiteral("Couldn't start the MMOD service.");
    return false;
}

std::optional<QJsonObject> Client::request(const QJsonObject& request, QString* error, bool startIfNeeded) {
    QLocalSocket socket;
    socket.connectToServer(name_);
    if (!socket.waitForConnected(500)) {
        if (!startIfNeeded) {
            *error = QStringLiteral("The MMOD service isn't running.");
            return std::nullopt;
        }
        if (!startService(error)) return std::nullopt;
        QElapsedTimer waited;
        waited.start();
        bool connected = false;
        while (!connected && waited.elapsed() < 15000) {
            QThread::msleep(150);
            socket.connectToServer(name_);
            connected = socket.waitForConnected(500);
        }
        if (!connected) {
            *error = QStringLiteral("Started the MMOD service but couldn't connect to it.");
            return std::nullopt;
        }
    }
    socket.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
    socket.flush();
    QByteArray line;
    QElapsedTimer waited;
    waited.start();
    while (!line.endsWith('\n') && waited.elapsed() < 30 * 60 * 1000) {  // big scans can take a while
        if (!socket.waitForReadyRead(1000)) {
            if (socket.state() != QLocalSocket::ConnectedState) break;
            continue;
        }
        line += socket.readAll();
    }
    if (!line.endsWith('\n')) {
        *error = QStringLiteral("The MMOD service didn't answer.");
        return std::nullopt;
    }
    return QJsonDocument::fromJson(line).object();
}

}  // namespace mmod::app::service
