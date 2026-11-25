#pragma once

#include <QJsonObject>
#include <QString>
#include <QWidget>

#include "service/session.hpp"

class QLabel;
class QTableWidget;

namespace mmod::app {

// Shows, live, every command local agents send through mmod-cli or MCP: when, from where, which
// tool with what input, and the result. Changes to the game are highlighted, errors in red.
class AgentActivityPanel final : public QWidget {
    Q_OBJECT

public:
    explicit AgentActivityPanel(QWidget* parent = nullptr);

    void setAccessEnabled(bool enabled, const QString& note = {});
    void commandStarted(const QString& client, const QString& tool, const QJsonObject& input);
    void commandFinished(const service::Activity& activity);
    int rowCount() const;

    static constexpr int kMaxRows = 1000;

private:
    QLabel* statusLabel_ = nullptr;
    QTableWidget* table_ = nullptr;
    int runningRow_ = -1;
};

// "player.Health value=999 reason=..." from a tool's JSON input.
QString describeInput(const QJsonObject& input);

}  // namespace mmod::app
