#include "transport.hpp"

#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>

namespace mmod::app::ai {

HttpTransport::HttpTransport(QString apiKey, QObject* parent)
    : Transport(parent), apiKey_(std::move(apiKey)), network_(new QNetworkAccessManager(this)) {}

void HttpTransport::send(const QJsonObject& body) {
    QNetworkRequest request(QUrl(QStringLiteral("https://api.anthropic.com/v1/messages")));
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    request.setRawHeader("x-api-key", apiKey_.toUtf8());
    request.setRawHeader("anthropic-version", kApiVersion);
    request.setRawHeader("anthropic-beta", kBetas);
    request.setTransferTimeout(10 * 60 * 1000);  // long thinking turns can take minutes

    reply_ = network_->post(request, QJsonDocument(body).toJson(QJsonDocument::Compact));
    QNetworkReply* reply = reply_;
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        if (reply->error() == QNetworkReply::OperationCanceledError && reply_ != reply) return;  // aborted
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray data = reply->readAll();
        const QJsonObject json = QJsonDocument::fromJson(data).object();

        if (status == 200 && !json.isEmpty()) {
            emit replied(json);
            return;
        }
        QString message = json.value(QStringLiteral("error")).toObject().value(QStringLiteral("message")).toString();
        if (message.isEmpty()) message = reply->errorString();
        bool retryAfterOk = false;
        int retryAfter = QString::fromLatin1(reply->rawHeader("retry-after")).toInt(&retryAfterOk);
        if (!retryAfterOk) retryAfter = -1;
        const bool retryable = status == 0 || status == 408 || status == 409 || status == 429 || status >= 500;
        emit failed(status, message, retryable, retryAfter);
    });
}

void HttpTransport::abort() {
    if (reply_) {
        QNetworkReply* reply = reply_;
        reply_ = nullptr;
        reply->abort();
    }
}

}  // namespace mmod::app::ai
