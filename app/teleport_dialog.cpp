#include "teleport_dialog.hpp"

#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QSettings>
#include <QVBoxLayout>

namespace mmod::app {
namespace {

QString text(const mmod::unreal::Position& p) {
    return QStringLiteral("%1, %2, %3").arg(p.x, 0, 'f', 1).arg(p.y, 0, 'f', 1).arg(p.z, 0, 'f', 1);
}

}  // namespace

TeleportDialog::TeleportDialog(Mover mover, QWidget* parent) : QDialog(parent), mover_(std::move(mover)) {
    setObjectName(QStringLiteral("teleportDialog"));
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowTitle(tr("Teleport %1").arg(mover_.what));
    auto* layout = new QVBoxLayout(this);
    now_ = new QLabel;
    now_->setObjectName(QStringLiteral("teleportNow"));
    now_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto* top = new QHBoxLayout;
    auto* refreshButton = new QPushButton(tr("Refresh"));
    top->addWidget(now_, 1);
    top->addWidget(refreshButton);
    layout->addLayout(top);
    if (!mover_.units.isEmpty()) {
        auto* units = new QLabel(mover_.units);
        units->setForegroundRole(QPalette::PlaceholderText);
        layout->addWidget(units);
    }

    list_ = new QListWidget;
    list_->setObjectName(QStringLiteral("teleportSpots"));
    layout->addWidget(list_, 1);
    auto* spotButtons = new QHBoxLayout;
    auto* save = new QPushButton(tr("Save this spot…"));
    save->setObjectName(QStringLiteral("teleportSave"));
    auto* go = new QPushButton(tr("Go there"));
    go->setObjectName(QStringLiteral("teleportGo"));
    auto* remove = new QPushButton(tr("Delete"));
    spotButtons->addWidget(save);
    spotButtons->addWidget(go);
    spotButtons->addStretch();
    spotButtons->addWidget(remove);
    layout->addLayout(spotButtons);

    auto* moveRow = new QHBoxLayout;
    moveRow->addWidget(new QLabel(tr("Move by:")));
    for (auto** box : {&dx_, &dy_, &dz_}) {
        *box = new QDoubleSpinBox;
        (*box)->setRange(-1e7, 1e7);
        (*box)->setDecimals(1);
        moveRow->addWidget(*box);
    }
    dx_->setPrefix(QStringLiteral("x "));
    dy_->setPrefix(QStringLiteral("y "));
    dz_->setPrefix(QStringLiteral("z "));
    auto* move = new QPushButton(tr("Move"));
    move->setObjectName(QStringLiteral("teleportMove"));
    moveRow->addWidget(move);
    layout->addLayout(moveRow);
    status_ = new QLabel;
    status_->setObjectName(QStringLiteral("teleportStatus"));
    status_->setWordWrap(true);
    layout->addWidget(status_);

    connect(refreshButton, &QPushButton::clicked, this, &TeleportDialog::refresh);
    connect(save, &QPushButton::clicked, this, [this] {
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("Save this spot"), tr("Name:"), QLineEdit::Normal,
                                                   tr("Spot %1").arg(spots_.size() + 1), &ok);
        if (!ok) return;
        QString error;
        report(saveHere(name, &error), error, tr("Saved \"%1\".").arg(name));
    });
    connect(go, &QPushButton::clicked, this, [this] {
        QString error;
        report(goTo(list_->currentRow(), &error), error, tr("Moved."));
    });
    connect(list_, &QListWidget::itemDoubleClicked, go, &QPushButton::click);
    connect(remove, &QPushButton::clicked, this, [this] {
        const int row = list_->currentRow();
        if (row < 0 || row >= spots_.size()) return;
        spots_.removeAt(row);
        storeSpots();
        loadSpots();
    });
    connect(move, &QPushButton::clicked, this, [this] {
        QString error;
        report(moveBy(dx_->value(), dy_->value(), dz_->value(), &error), error, tr("Moved."));
    });
    loadSpots();
    refresh();
    resize(520, 420);
}

void TeleportDialog::report(bool ok, const QString& error, const QString& done) {
    status_->setText(ok ? done : error);
    refresh();
}

void TeleportDialog::refresh() {
    QString error;
    const auto at = mover_.get(&error);
    now_->setText(at ? tr("Now at %1").arg(text(*at)) : tr("Can't tell where it is: %1").arg(error));
}

void TeleportDialog::loadSpots() {
    spots_.clear();
    list_->clear();
    const auto json = QJsonDocument::fromJson(QSettings().value("teleport/" + mover_.gameKey).toByteArray()).array();
    for (const auto& v : json) {
        const QJsonObject o = v.toObject();
        Spot s{o.value("name").toString(), {o.value("x").toDouble(), o.value("y").toDouble(), o.value("z").toDouble()},
               o.value("level").toString()};
        spots_ << s;
        list_->addItem(s.level.isEmpty() ? QStringLiteral("%1   (%2)").arg(s.name, text(s.at))
                                         : QStringLiteral("%1   (%2, in %3)").arg(s.name, text(s.at), s.level));
    }
}

void TeleportDialog::storeSpots() {
    QJsonArray json;
    for (const auto& s : spots_) {
        json.append(QJsonObject{{"name", s.name}, {"x", s.at.x}, {"y", s.at.y}, {"z", s.at.z}, {"level", s.level}});
    }
    QSettings().setValue("teleport/" + mover_.gameKey, QJsonDocument(json).toJson(QJsonDocument::Compact));
}

int TeleportDialog::spotCount() const {
    return static_cast<int>(spots_.size());
}

bool TeleportDialog::saveHere(const QString& name, QString* error) {
    QString why;
    const auto at = mover_.get(&why);
    if (!at) {
        if (error) *error = why;
        return false;
    }
    spots_ << Spot{name.trimmed().isEmpty() ? tr("Spot %1").arg(spots_.size() + 1) : name.trimmed(), *at,
                   mover_.level ? mover_.level() : QString()};
    storeSpots();
    loadSpots();
    return true;
}

bool TeleportDialog::goTo(int spot, QString* error) {
    if (spot < 0 || spot >= spots_.size()) {
        if (error) *error = tr("Choose a saved spot first.");
        return false;
    }
    const QString here = mover_.level ? mover_.level() : QString();
    if (!spots_[spot].level.isEmpty() && !here.isEmpty() && spots_[spot].level != here) {
        if (error) *error = tr("That spot is in %1, and %2 is loaded now.").arg(spots_[spot].level, here);
        return false;
    }
    QString why;
    if (!mover_.set(spots_[spot].at, &why)) {
        if (error) *error = why;
        return false;
    }
    return true;
}

bool TeleportDialog::moveBy(double dx, double dy, double dz, QString* error) {
    QString why;
    auto at = mover_.get(&why);
    if (!at) {
        if (error) *error = why;
        return false;
    }
    at->x += dx;
    at->y += dy;
    at->z += dz;
    if (!mover_.set(*at, &why)) {
        if (error) *error = why;
        return false;
    }
    return true;
}

}  // namespace mmod::app
