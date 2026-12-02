#include "unity_scene_view.hpp"

#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <mmod/core/mono.hpp>

namespace mmod::app {
namespace {

enum Column { NameColumn, ActiveColumn, PositionColumn, ScaleColumn, IdColumn };
constexpr int kIdRole = Qt::UserRole + 1;
constexpr int kLoadedRole = Qt::UserRole + 2;  // children read already

}  // namespace

UnitySceneView::UnitySceneView(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("unitySceneView"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    auto* top = new QHBoxLayout;
    status_ = new QLabel(tr("Connect to the game's C# code to see its scenes."));
    status_->setObjectName(QStringLiteral("unitySceneStatus"));
    status_->setWordWrap(true);
    refresh_ = new QPushButton(tr("Refresh"));
    refresh_->setObjectName(QStringLiteral("unitySceneRefresh"));
    refresh_->setToolTip(tr("Read the loaded scenes again (after the game loads another level)"));
    top->addWidget(status_, 1);
    top->addWidget(refresh_);
    layout->addLayout(top);

    tree_ = new QTreeWidget;
    tree_->setObjectName(QStringLiteral("unitySceneTree"));
    tree_->setHeaderLabels({tr("Object"), tr("Active"), tr("Position (x, y, z)"), tr("Scale"), tr("ID")});
    tree_->setColumnWidth(NameColumn, 300);
    tree_->setColumnWidth(ActiveColumn, 60);
    tree_->setColumnWidth(PositionColumn, 240);
    tree_->setColumnWidth(ScaleColumn, 160);
    tree_->setUniformRowHeights(true);
    tree_->setAlternatingRowColors(true);
    layout->addWidget(tree_, 1);
    auto* hint = new QLabel(tr("Untick Active to hide an object (and everything under it); double-click a position "
                               "or scale to change it. Changes happen in the game right away."));
    hint->setForegroundRole(QPalette::PlaceholderText);
    hint->setWordWrap(true);
    layout->addWidget(hint);

    connect(refresh_, &QPushButton::clicked, this, &UnitySceneView::refresh);
    connect(tree_, &QTreeWidget::itemExpanded, this, &UnitySceneView::expand);
    connect(tree_, &QTreeWidget::itemDoubleClicked, this, &UnitySceneView::edit);
    connect(tree_, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem* item, int column) {
        if (filling_ || column != ActiveColumn || !item->data(NameColumn, kIdRole).isValid()) return;
        const bool on = item->checkState(ActiveColumn) == Qt::Checked;
        QString error;
        if (!setValue(item->data(NameColumn, kIdRole).toInt(), QStringLiteral("active"), on ? "1" : "0", &error)) {
            QMessageBox::warning(this, tr("Scene"), error);
        }
    });
    setClient(nullptr);
}

void UnitySceneView::setClient(std::shared_ptr<mmod::mono::Client> client) {
    client_ = std::move(client);
    tree_->clear();
    refresh_->setEnabled(client_ != nullptr);
    status_->setText(client_ ? tr("Press Refresh to read the game's scenes.")
                             : tr("Connect to the game's C# code to see its scenes."));
}

void UnitySceneView::fill(QTreeWidgetItem* item, const void* p) {
    const auto& n = *static_cast<const mmod::mono::SceneNode*>(p);
    filling_ = true;
    item->setText(NameColumn, QString::fromStdString(n.name));
    item->setData(NameColumn, kIdRole, n.id);
    item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
    item->setCheckState(ActiveColumn, n.active ? Qt::Checked : Qt::Unchecked);
    item->setText(PositionColumn, QString::fromStdString(n.position).replace(QLatin1Char(','), QStringLiteral(", ")));
    item->setText(ScaleColumn, QString::fromStdString(n.scale).replace(QLatin1Char(','), QStringLiteral(", ")));
    item->setText(IdColumn, QString::number(n.id));
    if (!n.active) {
        for (int c = 0; c < tree_->columnCount(); ++c) item->setForeground(c, palette().brush(QPalette::PlaceholderText));
    } else {
        for (int c = 0; c < tree_->columnCount(); ++c) item->setForeground(c, palette().brush(QPalette::Text));
    }
    if (n.children > 0 && !item->data(NameColumn, kLoadedRole).toBool() && item->childCount() == 0) {
        item->addChild(new QTreeWidgetItem(QStringList{tr("…")}));  // so it can be opened
    }
    filling_ = false;
}

void UnitySceneView::refresh() {
    if (!client_) return;
    std::string error;
    int more = 0;
    const auto roots = client_->scene_roots(&error, &more);
    tree_->clear();
    if (!roots) {
        status_->setText(tr("Couldn't read the scenes: %1").arg(QString::fromStdString(error)));
        return;
    }
    QTreeWidgetItem* sceneItem = nullptr;
    std::string scene = "\x01";
    int scenes = 0;
    for (const auto& n : *roots) {
        if (!sceneItem || n.scene != scene) {
            scene = n.scene;
            sceneItem = new QTreeWidgetItem(tree_, QStringList{tr("Scene: %1").arg(QString::fromStdString(scene))});
            QFont bold = sceneItem->font(NameColumn);
            bold.setBold(true);
            sceneItem->setFont(NameColumn, bold);
            sceneItem->setExpanded(true);
            ++scenes;
        }
        auto* item = new QTreeWidgetItem(sceneItem);
        fill(item, &n);
    }
    status_->setText(tr("%n scene(s), %1 top-level objects%2.", nullptr, scenes)
                         .arg(roots->size())
                         .arg(more ? tr(" (%1 more not shown)").arg(more) : QString()));
}

void UnitySceneView::expand(QTreeWidgetItem* item) {
    if (!client_ || !item->data(NameColumn, kIdRole).isValid() || item->data(NameColumn, kLoadedRole).toBool()) return;
    std::string error;
    const auto children = client_->scene_children(item->data(NameColumn, kIdRole).toInt(), &error);
    qDeleteAll(item->takeChildren());
    item->setData(NameColumn, kLoadedRole, true);
    if (!children) {
        item->addChild(new QTreeWidgetItem(QStringList{tr("(couldn't read: %1)").arg(QString::fromStdString(error))}));
        return;
    }
    for (const auto& n : *children) fill(new QTreeWidgetItem(item), &n);
}

QTreeWidgetItem* UnitySceneView::findItem(qint32 id) const {
    for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
        if ((*it)->data(NameColumn, kIdRole).isValid() && (*it)->data(NameColumn, kIdRole).toInt() == id) return *it;
    }
    return nullptr;
}

bool UnitySceneView::setValue(qint32 id, const QString& field, const QString& value, QString* error) {
    if (!client_) {
        if (error) *error = tr("Not connected to the game's C# code.");
        return false;
    }
    std::string why;
    const auto old = client_->scene_set(id, field.toStdString(), value.toStdString(), &why);
    if (!old) {
        if (error) *error = QString::fromStdString(why);
        if (auto* item = findItem(id)) {  // show what's really there
            if (const auto node = client_->scene_object(id)) fill(item, &*node);
        }
        return false;
    }
    if (auto* item = findItem(id)) {
        if (const auto node = client_->scene_object(id)) {
            fill(item, &*node);
            emit logMessage(tr("Scene: %1's %2 is now %3 (was %4).")
                                .arg(QString::fromStdString(node->name), field, value, QString::fromStdString(*old)));
        }
    }
    return true;
}

void UnitySceneView::edit(QTreeWidgetItem* item, int column) {
    if ((column != PositionColumn && column != ScaleColumn) || !item->data(NameColumn, kIdRole).isValid()) return;
    const bool position = column == PositionColumn;
    bool ok = false;
    const QString text = QInputDialog::getText(this, position ? tr("Position") : tr("Scale"),
                                               tr("%1 of %2 (x, y, z):").arg(position ? tr("World position") : tr("Scale"),
                                                                             item->text(NameColumn)),
                                               QLineEdit::Normal, item->text(column), &ok);
    if (!ok) return;
    QStringList parts = text.split(QRegularExpression(QStringLiteral("[,;\\s]+")), Qt::SkipEmptyParts);
    if (parts.size() != 3) {
        QMessageBox::warning(this, tr("Scene"), tr("Give three numbers: x, y, z."));
        return;
    }
    QString error;
    if (!setValue(item->data(NameColumn, kIdRole).toInt(), position ? "position" : "scale", parts.join(QLatin1Char(',')), &error)) {
        QMessageBox::warning(this, tr("Scene"), error);
    }
}

}  // namespace mmod::app
