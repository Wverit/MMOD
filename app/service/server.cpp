#include "server.hpp"

#include <windows.h>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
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

std::optional<QString> whoIsServing(const QString& name) {
    QString error;
    const auto reply = Client(name).request({{"cmd", "ping"}}, &error, false, 3000);
    if (!reply) return std::nullopt;
    return reply->value("kind").toString(QStringLiteral("service"));
}

// ---- Server ---------------------------------------------------------------------------------

Server::Server(Session* session, QObject* parent) : QObject(parent), session_(session) {
    idle_ = new QTimer(this);
    idle_->setInterval(kIdleMinutes * 60 * 1000);
    connect(idle_, &QTimer::timeout, this, [this] {
        if (session_->hasFrozenValues()) return;  // freezes need us; keep holding them
        emit shutdownRequested();
    });
}

void Server::setIdleShutdown(bool enabled) {
    if (enabled) {
        idle_->start();
    } else {
        idle_->stop();
    }
}

bool Server::isListening() const {
    return server_ && server_->isListening();
}

void Server::close() {
    if (server_) {
        server_->close();
        server_->deleteLater();
        server_ = nullptr;
    }
}

bool Server::listen(const QString& name, QString* error) {
    close();
    server_ = new QLocalServer(this);
    server_->setSocketOptions(QLocalServer::UserAccessOption);  // only this Windows user
    if (!server_->listen(name)) {
        *error = server_->errorString();
        close();
        return false;
    }
    connect(server_, &QLocalServer::newConnection, this, [this] {
        while (QLocalSocket* socket = server_ ? server_->nextPendingConnection() : nullptr) {
            connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
            connect(socket, &QLocalSocket::readyRead, this, [this, socket] {
                while (socket->canReadLine()) {
                    const QJsonObject request = QJsonDocument::fromJson(socket->readLine()).object();
                    if (idle_->isActive()) idle_->start();
                    const QJsonObject reply = handle(request);
                    socket->write(QJsonDocument(reply).toJson(QJsonDocument::Compact) + '\n');
                    socket->flush();
                    if (request.value("cmd").toString() == QLatin1String("shutdown") && !session_->isHosted()) {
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
    const QString kind = session_->isHosted() ? QStringLiteral("window") : QStringLiteral("service");
    if (cmd == QLatin1String("ping")) {
        return {{"ok", true}, {"result", "MMOD is serving agents."}, {"is_error", false}, {"kind", kind},
                {"version", QCoreApplication::applicationVersion()}};
    }
    if (cmd == QLatin1String("shutdown")) {
        // The window only stops serving when the user closes it or switches agent access off.
        return {{"ok", true},
                {"result", session_->isHosted() ? "MMOD's window is serving agents; close it or switch agent access off "
                                                  "in its Tools menu to stop."
                                                : "MMOD service stopped."},
                {"is_error", false}, {"kind", kind}};
    }
    if (!request.contains("tool")) return {{"ok", false}, {"result", "Bad request."}, {"is_error", true}};
    return session_->handle(request);
}

// ---- Client ---------------------------------------------------------------------------------

bool Client::startService(QString* error, bool* window) {
    // Prefer MMOD's window, so the user can watch what agents do. The hidden service is for tests
    // (MMOD_HEADLESS=1) or when the window isn't installed next to mmod-cli.
    const QString exe = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("MMOD.exe"));
    *window = qEnvironmentVariableIsEmpty("MMOD_HEADLESS") && QFileInfo::exists(exe);
    // Outside the caller's job object when allowed, so MMOD outlives the command (agents often run
    // each command in a job that is cleaned up afterwards).
    for (const bool breakaway : {true, false}) {
        QProcess process;
        if (*window) {
            process.setProgram(exe);
        } else {
            process.setProgram(QCoreApplication::applicationFilePath());
            process.setArguments({QStringLiteral("daemon")});
        }
        const bool hidden = !*window;
        process.setCreateProcessArgumentsModifier([breakaway, hidden](QProcess::CreateProcessArguments* args) {
            if (hidden) args->flags |= CREATE_NO_WINDOW;
            if (breakaway) args->flags |= CREATE_BREAKAWAY_FROM_JOB;
            // None of mmod-cli's handles: the service outlives this command, and holding its
            // output (often a pipe the caller reads to the end) would keep the caller waiting.
            args->inheritHandles = false;
            args->startupInfo->dwFlags &= ~STARTF_USESTDHANDLES;
        });
        if (process.startDetached()) return true;
    }
    *error = *window ? QStringLiteral("Couldn't start MMOD.") : QStringLiteral("Couldn't start the MMOD service.");
    return false;
}

std::optional<QJsonObject> Client::request(const QJsonObject& request, QString* error, bool startIfNeeded,
                                           int timeoutMs) {
    QLocalSocket socket;
    socket.connectToServer(name_);
    if (!socket.waitForConnected(500)) {
        if (!startIfNeeded) {
            *error = QStringLiteral("MMOD isn't running.");
            return std::nullopt;
        }
        bool window = false;
        if (!startService(error, &window)) return std::nullopt;
        QElapsedTimer waited;
        waited.start();
        bool connected = false;
        while (!connected && waited.elapsed() < 30000) {
            QThread::msleep(200);
            socket.connectToServer(name_);
            connected = socket.waitForConnected(500);
        }
        if (!connected) {
            *error = window ? QStringLiteral("Started MMOD, but it isn't accepting agents. Check Tools > "
                                             "\"Let agents control MMOD\" in its window.")
                            : QStringLiteral("Started the MMOD service but couldn't connect to it.");
            return std::nullopt;
        }
    }
    socket.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
    socket.flush();
    QByteArray line;
    QElapsedTimer waited;
    waited.start();
    while (!line.endsWith('\n') && waited.elapsed() < timeoutMs) {
        if (!socket.waitForReadyRead(1000)) {
            if (socket.state() != QLocalSocket::ConnectedState) break;
            continue;
        }
        line += socket.readAll();
    }
    if (!line.endsWith('\n')) {
        *error = QStringLiteral("MMOD didn't answer.");
        return std::nullopt;
    }
    return QJsonDocument::fromJson(line).object();
}

}  // namespace mmod::app::service
