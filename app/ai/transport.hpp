#pragma once

#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QString>

class QNetworkAccessManager;
class QNetworkReply;

namespace mmod::app::ai {

// Sends one Messages API request and reports the reply. The assistant uses HttpTransport;
// tests substitute a scripted transport.
class Transport : public QObject {
    Q_OBJECT

public:
    using QObject::QObject;
    virtual void send(const QJsonObject& body) = 0;
    virtual void abort() {}

signals:
    void replied(const QJsonObject& response);
    // httpStatus is 0 for network errors. retryable: worth trying again (rate limit, overload,
    // server error, network). retryAfter: seconds the server asked to wait, or -1.
    void failed(int httpStatus, const QString& message, bool retryable, int retryAfter);
};

// POST https://api.anthropic.com/v1/messages with the API key.
class HttpTransport final : public Transport {
    Q_OBJECT

public:
    explicit HttpTransport(QString apiKey, QObject* parent = nullptr);
    void send(const QJsonObject& body) override;
    void abort() override;

    static constexpr const char* kApiVersion = "2026-10-21";
    static constexpr const char* kBetas = "server-side-fallback-2026-07-01";

private:
    QString apiKey_;
    QNetworkAccessManager* network_ = nullptr;
    QPointer<QNetworkReply> reply_;
};

}  // namespace mmod::app::ai
