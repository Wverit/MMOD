#include "agent_activity.hpp"

#include <QApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QPushButton>
#include <QTableWidget>
#include <QTime>
#include <QVBoxLayout>

#include "theme.hpp"

namespace mmod::app {
namespace {

enum Column { TimeColumn, FromColumn, ToolColumn, DetailsColumn, ResultColumn };

QString firstLine(const QString& text) {
    QString line = text.section('\n', 0, 0);
    if (line.size() > 200) line = line.left(200) + QStringLiteral("…");
    if (text.contains('\n')) line += QStringLiteral("  (…)");
    return line;
}

}  // namespace

QString describeInput(const QJsonObject& input) {
    QStringList parts;
    // The main argument first, without its name.
    for (const char* main : {"target", "path", "query"}) {
        if (input.contains(main)) parts << input.value(main).toVariant().toString();
    }
    for (auto it = input.begin(); it != input.end(); ++it) {
        if (it.key() == "target" || it.key() == "path" || it.key() == "query") continue;
        const QString value = it.value().isString() ? it.value().toString() : it.value().toVariant().toString();
        parts << QStringLiteral("%1=%2").arg(it.key(), value.contains(' ') ? '"' + value + '"' : value);
    }
    return parts.join(' ');
}

AgentActivityPanel::AgentActivityPanel(QWidget* parent) : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);
    auto* top = new QHBoxLayout;
    statusLabel_ = new QLabel;
    statusLabel_->setObjectName(QStringLiteral("agentStatusLabel"));
    statusLabel_->setWordWrap(true);
    auto* clear = new QPushButton(tr("Clear"));
    top->addWidget(statusLabel_, 1);
    top->addWidget(clear);
    layout->addLayout(top);

    table_ = new QTableWidget(0, 5, this);
    table_->setObjectName(QStringLiteral("agentActivityTable"));
    table_->setHorizontalHeaderLabels({tr("Time"), tr("From"), tr("Tool"), tr("Details"), tr("Result")});
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setAlternatingRowColors(true);
    table_->setWordWrap(false);
    table_->verticalHeader()->hide();
    table_->verticalHeader()->setDefaultSectionSize(22);
    table_->horizontalHeader()->setStretchLastSection(true);
    table_->setColumnWidth(TimeColumn, 80);
    table_->setColumnWidth(FromColumn, 50);
    table_->setColumnWidth(ToolColumn, 150);
    table_->setColumnWidth(DetailsColumn, 380);
    layout->addWidget(table_, 1);

    connect(clear, &QPushButton::clicked, this, [this] {
        table_->setRowCount(0);
        runningRow_ = -1;
    });
    setAccessEnabled(true);
}

void AgentActivityPanel::setAccessEnabled(bool enabled, const QString& note) {
    QString text = enabled ? tr("Local agents can control MMOD through <b>mmod-cli</b> or its MCP server "
                                "(<code>mmod-cli mcp</code>). Everything they do appears here and in the window. "
                                "Switch it off in Tools.")
                           : tr("Agent access is <b>off</b> (Tools &gt; Let agents control MMOD).");
    if (!note.isEmpty()) text += QStringLiteral(" ") + note.toHtmlEscaped();
    statusLabel_->setText(text);
}

int AgentActivityPanel::rowCount() const {
    return table_->rowCount();
}

void AgentActivityPanel::commandStarted(const QString& client, const QString& tool, const QJsonObject& input) {
    if (table_->rowCount() >= kMaxRows) table_->removeRow(0);
    const int row = table_->rowCount();
    table_->insertRow(row);
    const QString details = describeInput(input);
    table_->setItem(row, TimeColumn, new QTableWidgetItem(QTime::currentTime().toString(QStringLiteral("HH:mm:ss"))));
    table_->setItem(row, FromColumn, new QTableWidgetItem(client));
    table_->setItem(row, ToolColumn, new QTableWidgetItem(tool));
    auto* detailsItem = new QTableWidgetItem(details);
    detailsItem->setToolTip(QString::fromUtf8(QJsonDocument(input).toJson(QJsonDocument::Indented)));
    table_->setItem(row, DetailsColumn, detailsItem);
    table_->setItem(row, ResultColumn, new QTableWidgetItem(tr("running…")));
    runningRow_ = row;
    table_->scrollToBottom();
}

void AgentActivityPanel::commandFinished(const service::Activity& activity) {
    int row = runningRow_;
    if (row < 0 || row >= table_->rowCount()) {
        commandStarted(activity.client, activity.tool, activity.input);
        row = runningRow_;
    }
    runningRow_ = -1;
    auto* result = table_->item(row, ResultColumn);
    result->setText(firstLine(activity.result) + QStringLiteral("  [%1 ms]").arg(activity.milliseconds));
    result->setToolTip(activity.result);
    result->setData(Qt::UserRole, activity.result);

    const QPalette palette = QApplication::palette();
    if (activity.isError) {
        for (int c = 0; c < table_->columnCount(); ++c) table_->item(row, c)->setForeground(changedValueColor(palette));
    } else if (activity.changesGame) {
        // Changes to the game stand out: bold, accent colour.
        for (int c = 0; c < table_->columnCount(); ++c) {
            auto* item = table_->item(row, c);
            QFont font = item->font();
            font.setBold(true);
            item->setFont(font);
            item->setForeground(palette.color(QPalette::Highlight));
        }
    }
    table_->scrollToBottom();
}

}  // namespace mmod::app
