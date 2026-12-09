#include "mods_dialog.hpp"

#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

namespace mmod::app {

namespace {
enum Column { On = 0, Name = 1, Into = 2, Files = 3, Size = 4 };
}

ModsDialog::ModsDialog(const QString& game, QWidget* parent) : QDialog(parent) {
    setWindowTitle(tr("Mods"));
    setObjectName(QStringLiteral("modsDialog"));
    setAttribute(Qt::WA_DeleteOnClose);
    resize(720, 480);

    auto* intro = new QLabel(
        tr("Keep each mod for a game in its own folder and switch it on and off with a tick. Switching a mod on copies its "
           "files into the game, after backing up the game's own files it replaces; off puts those back and takes out the "
           "files it added. Close the game first. MMOD keeps the mods and the backups in its own folder, never in the "
           "game's, and only copies mods' files (it never runs them). Games with anti-cheat are left alone."));
    intro->setWordWrap(true);

    game_ = new QLineEdit;
    game_->setObjectName(QStringLiteral("modsGameFolder"));
    game_->setPlaceholderText(tr("The game's folder (where its .exe is)"));
    auto* browse = new QPushButton(tr("Browse…"));
    browse->setObjectName(QStringLiteral("modsGameBrowse"));
    auto* gameRow = new QHBoxLayout;
    gameRow->addWidget(new QLabel(tr("Game:")));
    gameRow->addWidget(game_, 1);
    gameRow->addWidget(browse);

    list_ = new QTreeWidget;
    list_->setObjectName(QStringLiteral("modsList"));
    list_->setHeaderLabels({tr("On"), tr("Mod"), tr("Goes into"), tr("Files"), tr("Size")});
    list_->setRootIsDecorated(false);
    list_->header()->setSectionResizeMode(Name, QHeaderView::Stretch);
    list_->setToolTip(tr("Tick a mod to switch it on; untick it to put the game's own files back"));

    auto button = [](const QString& text, const char* name, const QString& tip) {
        auto* b = new QPushButton(text);
        b->setObjectName(QLatin1String(name));
        b->setToolTip(tip);
        return b;
    };
    auto* addFolder = button(tr("Add folder…"), "modsAddFolder", tr("Add a mod from a folder (copied into MMOD's mod folder)"));
    auto* addZip = button(tr("Add .zip…"), "modsAddZip", tr("Add a mod from a .zip file (unpacked into MMOD's mod folder)"));
    auto* into = button(tr("Goes into…"), "modsInstallTo",
                        tr("Where in the game's folder the mod's files go, e.g. Mods or Content\\Paks\\~mods"));
    auto* open = button(tr("Open its folder"), "modsOpenFolder", tr("Show the mod's files, where MMOD keeps them"));
    auto* remove = button(tr("Remove"), "modsRemove", tr("Take the mod out of MMOD's list (switch it off first)"));
    auto* allOff = button(tr("All off"), "modsAllOff", tr("Switch every mod off: the game's own files back"));
    auto* buttons = new QHBoxLayout;
    for (auto* b : {addFolder, addZip, into, open, remove}) buttons->addWidget(b);
    buttons->addStretch(1);
    buttons->addWidget(allOff);

    status_ = new QLabel;
    status_->setObjectName(QStringLiteral("modsStatus"));
    status_->setWordWrap(true);
    status_->setTextInteractionFlags(Qt::TextSelectableByMouse);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(intro);
    layout->addLayout(gameRow);
    layout->addWidget(list_, 1);
    layout->addLayout(buttons);
    layout->addWidget(status_);

    connect(browse, &QPushButton::clicked, this, [this] {
        const QString folder = QFileDialog::getExistingDirectory(this, tr("The game's folder"), game_->text());
        if (folder.isEmpty()) return;
        QString error;
        if (!setGame(folder, &error)) status_->setText(error);
    });
    connect(game_, &QLineEdit::editingFinished, this, [this] {
        if (library_ && QDir::cleanPath(game_->text()) == QDir::cleanPath(library_->game())) return;
        QString error;
        if (!game_->text().trimmed().isEmpty() && !setGame(game_->text(), &error)) status_->setText(error);
    });
    connect(list_, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem* item, int column) {
        if (column == On && !filling_) toggled(item);
    });
    auto add = [this](const QString& source) {
        if (source.isEmpty()) return;
        QString error;
        if (!addFrom(source, {}, {}, &error)) status_->setText(error);
    };
    connect(addFolder, &QPushButton::clicked, this, [this, add] {
        if (!library_) return status_->setText(tr("Pick the game's folder first."));
        add(QFileDialog::getExistingDirectory(this, tr("A mod's folder")));
    });
    connect(addZip, &QPushButton::clicked, this, [this, add] {
        if (!library_) return status_->setText(tr("Pick the game's folder first."));
        add(QFileDialog::getOpenFileName(this, tr("A mod's .zip file"), {}, tr("Zip files (*.zip)")));
    });
    connect(into, &QPushButton::clicked, this, [this] {
        const QString mod = selected();
        if (mod.isEmpty()) return status_->setText(tr("Pick a mod first."));
        bool ok = false;
        const QString now = library_->mod(mod) ? library_->mod(mod)->installTo : QString();
        const QString text = QInputDialog::getText(this, tr("Where the mod goes"),
                                                   tr("Folder inside the game's folder (empty: the game's top folder):"),
                                                   QLineEdit::Normal, QDir::toNativeSeparators(now), &ok);
        if (!ok) return;
        QString error;
        if (!library_->setInstallTo(mod, text, &error)) return status_->setText(error);
        refresh();
    });
    connect(open, &QPushButton::clicked, this, [this] {
        const QString mod = selected();
        if (mod.isEmpty()) return status_->setText(tr("Pick a mod first."));
        QDesktopServices::openUrl(QUrl::fromLocalFile(library_->modFolder(mod)));
    });
    connect(remove, &QPushButton::clicked, this, [this] {
        const QString mod = selected();
        if (mod.isEmpty()) return status_->setText(tr("Pick a mod first."));
        if (QMessageBox::question(this, tr("Remove a mod"),
                                  tr("Remove \"%1\" from MMOD's list? Its copy in MMOD's mod folder is deleted (the file or folder "
                                     "you added it from isn't touched).")
                                      .arg(mod)) != QMessageBox::Yes) {
            return;
        }
        QString error;
        if (!library_->removeMod(mod, &error)) return status_->setText(error);
        status_->setText(tr("Removed \"%1\".").arg(mod));
        refresh();
    });
    connect(allOff, &QPushButton::clicked, this, [this] {
        if (!library_) return;
        report(library_->allOff(), tr("Every mod is off; the game's own files are back."));
        refresh();
    });

    const QString start = game.isEmpty() ? QSettings().value(QStringLiteral("mods/game")).toString() : game;
    if (!start.isEmpty()) {
        QString error;
        if (!setGame(start, &error)) {
            game_->setText(QDir::toNativeSeparators(start));
            status_->setText(error);
        }
    }
}

bool ModsDialog::setGame(const QString& folder, QString* error) {
    auto library = std::make_unique<ModLibrary>(folder);
    QString e;
    if (!library->open(&e)) {
        if (error) *error = e;
        return false;
    }
    library_ = std::move(library);
    game_->setText(QDir::toNativeSeparators(library_->game()));
    QSettings().setValue(QStringLiteral("mods/game"), library_->game());
    status_->setText(library_->recovered().join('\n'));
    for (const QString& line : library_->recovered()) emit logMessage(tr("Mods: %1").arg(line));
    refresh();
    return true;
}

bool ModsDialog::addFrom(const QString& source, const QString& name, const QString& installTo, QString* error) {
    if (!library_) {
        if (error) *error = tr("Pick the game's folder first.");
        return false;
    }
    QString added;
    if (!library_->addMod(source, name, installTo, error, &added)) return false;
    status_->setText(tr("Added \"%1\". Tick it to switch it on. If its files belong in a folder inside the game (Mods, "
                        "plugins…), set that with Goes into… first.")
                         .arg(added));
    refresh();
    return true;
}

void ModsDialog::refresh() {
    const QString was = selected();
    filling_ = true;
    list_->clear();
    if (library_) {
        for (const ModInfo& m : library_->mods()) {
            auto* item = new QTreeWidgetItem(list_);
            item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
            item->setCheckState(On, m.enabled ? Qt::Checked : Qt::Unchecked);
            item->setText(Name, m.name);
            item->setText(Into, m.installTo.isEmpty() ? tr("(the game's folder)") : QDir::toNativeSeparators(m.installTo));
            item->setText(Files, QString::number(m.files));
            item->setText(Size, QLocale().formattedDataSize(m.bytes));
            if (m.name == was) list_->setCurrentItem(item);
        }
    }
    for (int c = 0; c < list_->columnCount(); ++c) {
        if (c != Name) list_->resizeColumnToContents(c);
    }
    filling_ = false;
}

QString ModsDialog::selected() const {
    const auto* item = list_->currentItem();
    return item ? item->text(Name) : QString();
}

void ModsDialog::toggled(QTreeWidgetItem* item) {
    if (!library_) return;
    const QString mod = item->text(Name);
    const bool on = item->checkState(On) == Qt::Checked;
    const ModChange change = library_->setEnabled(mod, on);
    report(change, on ? tr("\"%1\" is on.").arg(mod) : tr("\"%1\" is off; the game's own files are back.").arg(mod));
    refresh();
}

void ModsDialog::report(const ModChange& change, const QString& done) {
    const QString details = change.text();
    status_->setText(change.ok ? done + (details.isEmpty() ? QString() : '\n' + details) : details);
    emit logMessage(tr("Mods: %1").arg(change.ok ? done : change.error));
}

}  // namespace mmod::app
