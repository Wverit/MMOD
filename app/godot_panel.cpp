#include "godot_panel.hpp"

#include <QApplication>
#include <QClipboard>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <cstring>

#include "target_text.hpp"

namespace mmod::app {
namespace {

enum Column { NameColumn, ValueColumn, TypeColumn };

bool numeric(std::uint32_t type) {
    return type == mmod::godot::Bool || type == mmod::godot::Int || type == mmod::godot::Float;
}

}  // namespace

GodotPanel::GodotPanel(QWidget* parent) : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    statusLabel_ = new QLabel(tr("Attach to a Godot 4 game to browse its scene tree."), this);
    statusLabel_->setObjectName(QStringLiteral("godotStatus"));
    statusLabel_->setWordWrap(true);
    layout->addWidget(statusLabel_);

    auto* top = new QHBoxLayout;
    searchEdit_ = new QLineEdit(this);
    searchEdit_->setObjectName(QStringLiteral("godotSearchEdit"));
    searchEdit_->setPlaceholderText(tr("Find nodes by name, e.g. player (Enter); empty shows the whole tree"));
    searchEdit_->setClearButtonEnabled(true);
    top->addWidget(searchEdit_, 1);
    layout->addLayout(top);

    tree_ = new QTreeWidget(this);
    tree_->setObjectName(QStringLiteral("godotTree"));
    tree_->setHeaderLabels({tr("Name"), tr("Value"), tr("Type")});
    tree_->setContextMenuPolicy(Qt::CustomContextMenu);
    tree_->header()->setSectionResizeMode(NameColumn, QHeaderView::Interactive);
    tree_->setColumnWidth(NameColumn, 320);
    tree_->setColumnWidth(ValueColumn, 220);
    layout->addWidget(tree_, 1);

    auto* bottom = new QHBoxLayout;
    auto* hint = new QLabel(tr("Expand a node for its children and its script's variables. Double-click a bool, int or float "
                               "value to change it."),
                            this);
    hint->setForegroundRole(QPalette::PlaceholderText);
    hint->setWordWrap(true);
    bottom->addWidget(hint, 1);
    addButton_ = new QPushButton(tr("Add to address list"), this);
    addButton_->setObjectName(QStringLiteral("godotAddButton"));
    bottom->addWidget(addButton_);
    layout->addLayout(bottom);

    refreshTimer_ = new QTimer(this);
    refreshTimer_->setInterval(500);
    connect(refreshTimer_, &QTimer::timeout, this, &GodotPanel::refreshValues);
    connect(searchEdit_, &QLineEdit::returnPressed, this, [this] { searchFor(searchEdit_->text()); });
    connect(tree_, &QTreeWidget::itemExpanded, this, &GodotPanel::populate);
    connect(tree_, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* item, int column) {
        if (column == ValueColumn) editValue(item);
    });
    connect(tree_, &QTreeWidget::customContextMenuRequested, this, &GodotPanel::showMenu);
    connect(addButton_, &QPushButton::clicked, this, [this] { addToList(tree_->currentItem()); });
    connect(tree_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem* item) {
        const auto it = item ? nodes_.find(item) : nodes_.end();
        addButton_->setEnabled(it != nodes_.end() && it->second.isVariable && reader_ &&
                               numeric(process_->read<std::uint32_t>(it->second.variant).value_or(0)));
    });
    addButton_->setEnabled(false);
}

void GodotPanel::setProcess(mmod::Process* process, const mmod::ModuleMap&) {
    process_ = process;
    reader_ = nullptr;
    nodes_.clear();
    tree_->clear();
    refreshTimer_->stop();
    if (!process_) {
        statusLabel_->setText(tr("Attach to a Godot 4 game to browse its scene tree."));
        return;
    }
    QString error;
    if (!mmod::godot::is_godot(*process_, mmod::ModuleMap(process_->modules()))) return;
    reader_ = godotReader(*process_, &error);
    if (!reader_) {
        statusLabel_->setText(tr("A Godot game, but MMOD can't read it: %1").arg(error));
        emit logMessage(statusLabel_->text());
        return;
    }
    statusLabel_->setText(tr("%1: %L2 objects. Scene tree below.")
                              .arg(QString::fromStdString(reader_->engine_name()))
                              .arg(reader_->object_count()));
    emit logMessage(tr("Godot found: %1.").arg(QString::fromStdString(reader_->engine_name())));
    showRoot();
    refreshTimer_->start();
    emit ready();
}

QTreeWidgetItem* GodotPanel::addNodeItem(QTreeWidgetItem* parent, mmod::Address node) {
    auto* item = parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(tree_);
    item->setText(NameColumn, QString::fromStdString(reader_->node_name(node)));
    item->setText(TypeColumn, QString::fromStdString(reader_->class_name(node)));
    const auto vars = reader_->variables(node);
    if (!vars.empty()) item->setText(ValueColumn, tr("script, %n variable(s)", nullptr, static_cast<int>(vars.size())));
    if (!vars.empty() || !reader_->children(node).empty()) item->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
    Node n;
    n.node = node;
    n.path = QString::fromStdString(reader_->node_path(node));
    item->setToolTip(NameColumn, QStringLiteral("godot:") + n.path);
    nodes_[item] = n;
    return item;
}

void GodotPanel::showRoot() {
    nodes_.clear();
    tree_->clear();
    if (!reader_) return;
    for (const auto child : reader_->children(reader_->root())) addNodeItem(nullptr, child);
}

void GodotPanel::populate(QTreeWidgetItem* item) {
    auto it = nodes_.find(item);
    if (it == nodes_.end() || it->second.populated || it->second.isVariable || !reader_) return;
    it->second.populated = true;
    const Node node = it->second;
    for (const auto& v : reader_->variables(node.node)) {
        auto* child = new QTreeWidgetItem(item, {QString::fromStdString(v.name), QString(),
                                                 QString::fromStdString(mmod::godot::variant_type_name(v.type))});
        child->setForeground(NameColumn, palette().brush(QPalette::Link));
        Node n;
        n.node = node.node;
        n.isVariable = true;
        n.variant = v.variant;
        n.path = node.path + "." + QString::fromStdString(v.name);
        child->setToolTip(NameColumn, QStringLiteral("godot:") + n.path);
        nodes_[child] = n;
    }
    for (const auto child : reader_->children(node.node)) addNodeItem(item, child);
    refreshValues();
}

void GodotPanel::refreshValues() {
    if (!reader_ || !isVisible()) return;
    for (auto& [item, node] : nodes_) {
        if (!node.isVariable) continue;
        bool shown = true;
        for (auto* p = item->parent(); p; p = p->parent()) shown = shown && p->isExpanded();
        if (!shown) continue;
        const QString text = QString::fromStdString(reader_->format_variant(node.variant));
        if (item->text(ValueColumn) != text) item->setText(ValueColumn, text);
        const auto type = QString::fromStdString(mmod::godot::variant_type_name(process_->read<std::uint32_t>(node.variant).value_or(0)));
        if (item->text(TypeColumn) != type) item->setText(TypeColumn, type);
    }
}

void GodotPanel::searchFor(const QString& text) {
    if (searchEdit_->text() != text) searchEdit_->setText(text);
    if (!reader_) return;
    if (text.trimmed().isEmpty()) {
        showRoot();
        return;
    }
    nodes_.clear();
    tree_->clear();
    for (const auto node : reader_->find_nodes(text.trimmed().toStdString(), 300)) {
        auto* item = addNodeItem(nullptr, node);
        item->setText(NameColumn, QString::fromStdString(reader_->node_path(node)));
    }
}

bool GodotPanel::showPath(const QString& path, QString* error) {
    if (!reader_) {
        if (error) *error = tr("Attach to a Godot game first.");
        return false;
    }
    std::string why;
    const auto target = mmod::godot::resolve_path(*reader_, path.toStdString(), &why);
    if (!target) {
        if (error) *error = QString::fromStdString(why);
        return false;
    }
    nodes_.clear();
    tree_->clear();
    auto* item = addNodeItem(nullptr, target->node);
    item->setText(NameColumn, QString::fromStdString(reader_->node_path(target->node)));
    item->setExpanded(true);
    if (target->variable) {
        for (int i = 0; i < item->childCount(); ++i) {
            if (item->child(i)->text(NameColumn) == QString::fromStdString(target->variable->name)) tree_->setCurrentItem(item->child(i));
        }
    }
    return true;
}

bool GodotPanel::setValue(QTreeWidgetItem* item, const QString& text, QString* error) {
    auto fail = [&](const QString& why) {
        if (error) *error = why;
        return false;
    };
    const auto it = item ? nodes_.find(item) : nodes_.end();
    if (it == nodes_.end() || !it->second.isVariable || !reader_) return fail(tr("Pick a script variable."));
    const auto type = process_->read<std::uint32_t>(it->second.variant).value_or(0);
    const QString t = text.trimmed();
    bool ok = false;
    std::vector<std::uint8_t> bytes;
    if (type == mmod::godot::Bool) {
        const QString l = t.toLower();
        ok = l == "true" || l == "false" || l == "1" || l == "0";
        bytes = {static_cast<std::uint8_t>(l == "true" || l == "1")};
    } else if (type == mmod::godot::Int) {
        const qlonglong v = t.toLongLong(&ok);
        bytes.resize(8);
        std::memcpy(bytes.data(), &v, 8);
    } else if (type == mmod::godot::Float) {
        const double v = t.toDouble(&ok);
        bytes.resize(8);
        std::memcpy(bytes.data(), &v, 8);
    } else {
        return fail(tr("Only bool, int and float variables can be changed here."));
    }
    if (!ok) return fail(tr("'%1' isn't a valid %2.").arg(t, QString::fromStdString(mmod::godot::variant_type_name(type))));
    if (!process_->write(it->second.variant + 8, bytes.data(), bytes.size())) return fail(tr("The write failed."));
    emit logMessage(tr("Set godot:%1 to %2.").arg(it->second.path, t));
    refreshValues();
    return true;
}

void GodotPanel::editValue(QTreeWidgetItem* item) {
    const auto it = item ? nodes_.find(item) : nodes_.end();
    if (it == nodes_.end() || !it->second.isVariable) return;
    bool ok = false;
    const QString text = QInputDialog::getText(this, tr("Change value"), tr("New value for %1:").arg(it->second.path), QLineEdit::Normal,
                                               item->text(ValueColumn), &ok);
    if (!ok) return;
    QString error;
    if (!setValue(item, text, &error)) QMessageBox::warning(this, tr("Couldn't change it"), error);
}

void GodotPanel::addToList(QTreeWidgetItem* item) {
    const auto it = item ? nodes_.find(item) : nodes_.end();
    if (it == nodes_.end() || !it->second.isVariable || !reader_) return;
    std::string why;
    const auto target = mmod::godot::resolve_path(*reader_, it->second.path.toStdString(), &why);
    if (!target || !target->value_type) {
        QMessageBox::warning(this, tr("Add to address list"),
                             target ? tr("Only bool, int and float variables can go in the address list.") : QString::fromStdString(why));
        return;
    }
    emit addPath(target->path, target->value_type->first, target->value_type->second, it->second.path);
}

void GodotPanel::showMenu(const QPoint& at) {
    auto* item = tree_->itemAt(at);
    const auto it = item ? nodes_.find(item) : nodes_.end();
    if (it == nodes_.end()) return;
    const Node node = it->second;
    QMenu menu(this);
    menu.addAction(tr("Copy path"), this, [node] { QApplication::clipboard()->setText(QStringLiteral("godot:") + node.path); });
    if (node.isVariable) {
        menu.addAction(tr("Change value…"), this, [this, item] { editValue(item); });
        menu.addAction(tr("Add to address list"), this, [this, item] { addToList(item); });
        menu.addAction(tr("Browse memory here"), this, [this, node] { emit browseMemoryRequested(node.variant); });
    } else {
        menu.addAction(tr("Browse memory here"), this, [this, node] { emit browseMemoryRequested(node.node); });
    }
    menu.exec(tree_->viewport()->mapToGlobal(at));
}

}  // namespace mmod::app
