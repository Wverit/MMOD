#include "player_prefs.hpp"

#include <QCloseEvent>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QStringDecoder>
#include <QTableWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <QCoreApplication>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace mmod::app {
namespace {

QString tr(const char* text) { return QCoreApplication::translate("PlayerPrefs", text); }

const QRegularExpression& unityName() {
    static const QRegularExpression re(QStringLiteral("^(.*)_h\\d+$"));
    return re;
}

// An open registry key, closed when done.
struct Key {
    HKEY h = nullptr;
    Key() = default;
    Key(const Key&) = delete;
    Key& operator=(const Key&) = delete;
    ~Key() {
        if (h) RegCloseKey(h);
    }
    bool open(const QString& path, REGSAM access) {
        return RegOpenKeyExW(HKEY_CURRENT_USER, reinterpret_cast<const wchar_t*>(path.utf16()), 0, access, &h) ==
               ERROR_SUCCESS;
    }
};

QStringList subkeys(HKEY key) {
    QStringList out;
    wchar_t name[256];
    for (DWORD i = 0;; ++i) {
        DWORD n = 256;
        const LONG r = RegEnumKeyExW(key, i, name, &n, nullptr, nullptr, nullptr, nullptr);
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r == ERROR_SUCCESS) out << QString::fromWCharArray(name, static_cast<int>(n));
    }
    return out;
}

QString shortest(double v) {
    char text[64];
    const auto r = std::to_chars(text, text + sizeof text, v);
    return QString::fromLatin1(text, r.ptr - text);
}

PlayerPref describe(const QString& valueName, DWORD type, const QByteArray& raw) {
    PlayerPref p;
    p.valueName = valueName;
    const auto m = unityName().match(valueName);
    p.name = m.hasMatch() ? m.captured(1) : valueName;
    p.regType = type;
    p.raw = raw;
    if (type == REG_DWORD && raw.size() == 4) {
        qint32 v;
        std::memcpy(&v, raw.constData(), 4);
        p.kind = PlayerPref::Kind::Whole;
        p.value = QString::number(v);
    } else if (type == REG_DWORD && raw.size() == 8) {
        double v;
        std::memcpy(&v, raw.constData(), 8);
        p.kind = PlayerPref::Kind::Number;
        p.value = shortest(v);
    } else if (type == REG_BINARY && raw.endsWith('\0')) {
        QStringDecoder utf8(QStringDecoder::Utf8);
        const QString text = utf8(QByteArrayView(raw).chopped(1));
        if (!utf8.hasError()) {
            p.kind = PlayerPref::Kind::Text;
            p.value = text;
        }
    }
    if (p.value.isEmpty() && p.kind == PlayerPref::Kind::Bytes) p.value = QString::fromLatin1(raw.toHex(' ').left(200));
    return p;
}

bool setRaw(const QString& key, const QString& valueName, DWORD type, const QByteArray& raw, QString* error) {
    Key k;
    if (!k.open(key, KEY_SET_VALUE)) {
        if (error) *error = tr("Couldn't open the game's PlayerPrefs to change them.");
        return false;
    }
    if (RegSetValueExW(k.h, reinterpret_cast<const wchar_t*>(valueName.utf16()), 0, type,
                       reinterpret_cast<const BYTE*>(raw.constData()), static_cast<DWORD>(raw.size())) != ERROR_SUCCESS) {
        if (error) *error = tr("Windows didn't let MMOD change %1.").arg(valueName);
        return false;
    }
    return true;
}

QString safeFileName(QString s) {
    static const QRegularExpression bad(QStringLiteral("[\\\\/:*?\"<>|]"));
    return s.replace(bad, QStringLiteral("_"));
}

}  // namespace

QStringList player_prefs_games(const QString& base) {
    QStringList out;
    Key root;
    if (!root.open(base, KEY_READ)) return out;
    for (const QString& company : subkeys(root.h)) {
        Key c;
        if (!c.open(base + QLatin1Char('\\') + company, KEY_READ)) continue;
        for (const QString& product : subkeys(c.h)) {
            Key p;
            if (!p.open(base + QLatin1Char('\\') + company + QLatin1Char('\\') + product, KEY_QUERY_VALUE)) continue;
            wchar_t name[16384];
            for (DWORD i = 0;; ++i) {
                DWORD n = 16384;
                const LONG r = RegEnumValueW(p.h, i, name, &n, nullptr, nullptr, nullptr, nullptr);
                if (r == ERROR_NO_MORE_ITEMS) break;
                if (r == ERROR_SUCCESS && unityName().match(QString::fromWCharArray(name, static_cast<int>(n))).hasMatch()) {
                    out << company + QLatin1Char('\\') + product;
                    break;
                }
            }
        }
    }
    out.sort(Qt::CaseInsensitive);
    return out;
}

std::optional<QVector<PlayerPref>> read_player_prefs(const QString& key, QString* error) {
    Key k;
    if (!k.open(key, KEY_QUERY_VALUE)) {
        if (error) *error = tr("Couldn't open %1.").arg(key);
        return std::nullopt;
    }
    QVector<PlayerPref> out;
    std::vector<wchar_t> name(16384);
    QByteArray data;
    for (DWORD i = 0;; ++i) {
        DWORD n = static_cast<DWORD>(name.size());
        DWORD type = 0;
        DWORD size = 0;
        LONG r = RegEnumValueW(k.h, i, name.data(), &n, nullptr, &type, nullptr, &size);
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r != ERROR_SUCCESS) continue;
        const QString valueName = QString::fromWCharArray(name.data(), static_cast<int>(n));
        data.resize(size);
        r = RegQueryValueExW(k.h, reinterpret_cast<const wchar_t*>(valueName.utf16()), nullptr, &type,
                             reinterpret_cast<BYTE*>(data.data()), &size);
        if (r != ERROR_SUCCESS) continue;
        data.resize(size);
        out.push_back(describe(valueName, type, data));
    }
    std::sort(out.begin(), out.end(), [](const PlayerPref& a, const PlayerPref& b) {
        return QString::compare(a.name, b.name, Qt::CaseInsensitive) < 0;
    });
    return out;
}

bool write_player_pref(const QString& key, const PlayerPref& pref, const QString& typed, QString* error) {
    const QString text = pref.kind == PlayerPref::Kind::Text ? typed : typed.trimmed();
    QByteArray raw;
    switch (pref.kind) {
    case PlayerPref::Kind::Whole: {
        bool ok = false;
        const qint64 v = text.toLongLong(&ok);
        if (!ok || v < std::numeric_limits<qint32>::min() || v > std::numeric_limits<qint32>::max()) {
            if (error) *error = tr("%1 holds a whole number (from -2147483648 to 2147483647).").arg(pref.name);
            return false;
        }
        const qint32 x = static_cast<qint32>(v);
        raw = QByteArray(reinterpret_cast<const char*>(&x), 4);
        break;
    }
    case PlayerPref::Kind::Number: {
        bool ok = false;
        const double v = text.toDouble(&ok);
        if (!ok || !std::isfinite(v)) {
            if (error) *error = tr("%1 holds a number.").arg(pref.name);
            return false;
        }
        raw = QByteArray(reinterpret_cast<const char*>(&v), 8);
        break;
    }
    case PlayerPref::Kind::Text: raw = text.toUtf8() + '\0'; break;
    case PlayerPref::Kind::Bytes:
        if (error) *error = tr("MMOD can't change this kind of value.");
        return false;
    }
    return setRaw(key, pref.valueName, pref.regType, raw, error);
}

bool save_player_prefs_backup(const QString& key, const QVector<PlayerPref>& prefs, const QString& file, QString* error) {
    QJsonArray values;
    for (const auto& p : prefs) {
        values.append(QJsonObject{{QStringLiteral("name"), p.valueName},
                                  {QStringLiteral("type"), static_cast<qint64>(p.regType)},
                                  {QStringLiteral("data"), QString::fromLatin1(p.raw.toBase64())}});
    }
    const QJsonObject root{{QStringLiteral("mmod"), QStringLiteral("Unity PlayerPrefs backup")},
                           {QStringLiteral("key"), key},
                           {QStringLiteral("values"), values}};
    QDir().mkpath(QFileInfo(file).absolutePath());
    QSaveFile out(file);
    if (!out.open(QIODevice::WriteOnly) || out.write(QJsonDocument(root).toJson()) < 0 || !out.commit()) {
        if (error) *error = tr("Couldn't write the backup %1.").arg(QDir::toNativeSeparators(file));
        return false;
    }
    return true;
}

int restore_player_prefs_backup(const QString& key, const QString& file, QString* error) {
    QFile in(file);
    if (!in.open(QIODevice::ReadOnly)) {
        if (error) *error = tr("Can't open %1.").arg(QDir::toNativeSeparators(file));
        return -1;
    }
    const QJsonObject root = QJsonDocument::fromJson(in.readAll()).object();
    if (root.value(QStringLiteral("mmod")).toString() != QLatin1String("Unity PlayerPrefs backup")) {
        if (error) *error = tr("That isn't an MMOD PlayerPrefs backup.");
        return -1;
    }
    if (root.value(QStringLiteral("key")).toString().compare(key, Qt::CaseInsensitive) != 0) {
        if (error) *error = tr("That backup is of another game's PlayerPrefs.");
        return -1;
    }
    int n = 0;
    for (const auto& v : root.value(QStringLiteral("values")).toArray()) {
        const QJsonObject o = v.toObject();
        if (!setRaw(key, o.value(QStringLiteral("name")).toString(), static_cast<DWORD>(o.value(QStringLiteral("type")).toInteger()),
                    QByteArray::fromBase64(o.value(QStringLiteral("data")).toString().toLatin1()), error)) {
            return -1;
        }
        ++n;
    }
    return n;
}

QString player_prefs_backup_folder() {
    QString folder = qEnvironmentVariable("MMOD_PREFS_BACKUP_DIR");
    if (folder.isEmpty()) {
        folder = QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation))
                     .filePath(QStringLiteral("MMOD/PlayerPrefs backups"));
    }
    return folder;
}

// ---- PlayerPrefsDialog -------------------------------------------------------------------------

namespace {
QString kindName(PlayerPref::Kind kind) {
    switch (kind) {
    case PlayerPref::Kind::Whole: return PlayerPrefsDialog::tr("Whole number");
    case PlayerPref::Kind::Number: return PlayerPrefsDialog::tr("Number");
    case PlayerPref::Kind::Text: return PlayerPrefsDialog::tr("Text");
    case PlayerPref::Kind::Bytes: break;
    }
    return PlayerPrefsDialog::tr("Bytes");
}
}  // namespace

PlayerPrefsDialog::PlayerPrefsDialog(QWidget* parent, const QString& base) : QDialog(parent), base_(base) {
    setObjectName(QStringLiteral("playerPrefsDialog"));
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowTitle(tr("Unity PlayerPrefs"));
    auto* layout = new QVBoxLayout(this);
    auto* intro = new QLabel(tr("Many Unity games keep settings and progress here (Windows' registry). Close the game "
                                "first: Unity writes these again when the game closes. Save keeps a backup of all "
                                "the game's values first."));
    intro->setWordWrap(true);
    layout->addWidget(intro);
    auto* top = new QHBoxLayout;
    games_ = new QComboBox;
    games_->setObjectName(QStringLiteral("playerPrefsGames"));
    games_->setMinimumContentsLength(30);
    games_->addItems(player_prefs_games(base_));
    filter_ = new QLineEdit;
    filter_->setObjectName(QStringLiteral("playerPrefsFilter"));
    filter_->setPlaceholderText(tr("Show only names or values containing…"));
    filter_->setClearButtonEnabled(true);
    top->addWidget(new QLabel(tr("Game:")));
    top->addWidget(games_, 1);
    top->addWidget(filter_, 1);
    layout->addLayout(top);
    table_ = new QTableWidget(0, 3);
    table_->setObjectName(QStringLiteral("playerPrefsTable"));
    table_->setHorizontalHeaderLabels({tr("Name"), tr("Value"), tr("Kind")});
    table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    table_->setColumnWidth(0, 300);
    table_->verticalHeader()->hide();
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setToolTip(tr("Double-click a value to change it, then Save."));
    layout->addWidget(table_, 1);
    auto* buttons = new QHBoxLayout;
    status_ = new QLabel;
    status_->setObjectName(QStringLiteral("playerPrefsStatus"));
    status_->setWordWrap(true);
    auto* reload = new QPushButton(tr("Reload"));
    auto* restore = new QPushButton(tr("Put back from a backup…"));
    restore->setObjectName(QStringLiteral("playerPrefsRestore"));
    saveButton_ = new QPushButton(tr("Save"));
    saveButton_->setObjectName(QStringLiteral("playerPrefsSave"));
    saveButton_->setEnabled(false);
    buttons->addWidget(status_, 1);
    buttons->addWidget(reload);
    buttons->addWidget(restore);
    buttons->addWidget(saveButton_);
    layout->addLayout(buttons);

    connect(games_, &QComboBox::currentTextChanged, this, [this](const QString& game) {
        if (game.isEmpty() || game == game_) return;
        if (modified() && QMessageBox::question(this, windowTitle(), tr("Discard your changes to %1?").arg(game_)) !=
                              QMessageBox::Yes) {
            const QSignalBlocker block(games_);
            games_->setCurrentText(game_);
            return;
        }
        QString error;
        if (!openGame(game, &error)) status_->setText(error);
    });
    connect(filter_, &QLineEdit::textChanged, this, [this] { filter(); });
    connect(table_, &QTableWidget::itemChanged, this, [this](QTableWidgetItem* item) {
        if (filling_ || item->column() != 1) return;
        QString error;
        const int index = item->data(Qt::UserRole).toInt();
        if (!setPending(index, item->text(), &error)) {
            status_->setText(error);
            QMetaObject::invokeMethod(this, [this] { fill(); }, Qt::QueuedConnection);
        }
    });
    connect(reload, &QPushButton::clicked, this, [this] {
        if (game_.isEmpty()) return;
        if (modified() && QMessageBox::question(this, windowTitle(), tr("Discard your changes?")) != QMessageBox::Yes) return;
        QString error;
        if (!openGame(game_, &error)) status_->setText(error);
    });
    connect(saveButton_, &QPushButton::clicked, this, [this] {
        QString error;
        status_->setText(save(&error) ? tr("Saved. The values as they were are kept in %1.")
                                            .arg(QDir::toNativeSeparators(lastBackup_))
                                      : error);
    });
    connect(restore, &QPushButton::clicked, this, [this] {
        if (game_.isEmpty()) return;
        const QString file = QFileDialog::getOpenFileName(this, tr("Put back from a backup"), player_prefs_backup_folder(),
                                                          tr("PlayerPrefs backups (*.json)"));
        if (file.isEmpty()) return;
        QString error;
        const int n = restore_player_prefs_backup(key(), file, &error);
        if (n < 0) {
            status_->setText(error);
            return;
        }
        openGame(game_);
        status_->setText(tr("Put back %n value(s) from %1.", nullptr, n).arg(QFileInfo(file).fileName()));
    });
    resize(980, 620);
    if (games_->count() == 0) {
        status_->setText(tr("No Unity game on this PC keeps PlayerPrefs here."));
    } else {
        openGame(games_->currentText());
    }
}

QString PlayerPrefsDialog::key() const { return base_ + QLatin1Char('\\') + game_; }

bool PlayerPrefsDialog::openGame(const QString& game, QString* error) {
    const QString old = game_;
    game_ = game;
    const auto read = read_player_prefs(key(), error);
    if (!read) {
        game_ = old;
        return false;
    }
    prefs_ = *read;
    pending_.clear();
    if (games_->currentText() != game) {
        const QSignalBlocker block(games_);
        if (games_->findText(game) < 0) games_->addItem(game);
        games_->setCurrentText(game);
    }
    setWindowTitle(tr("Unity PlayerPrefs: %1").arg(QString(game).replace(QLatin1Char('\\'), QStringLiteral(" / "))));
    status_->setText(tr("%n value(s).", nullptr, static_cast<int>(prefs_.size())));
    fill();
    return true;
}

int PlayerPrefsDialog::prefIndex(const QString& name) const {
    for (int i = 0; i < prefs_.size(); ++i) {
        if (prefs_[i].name == name) return i;
    }
    return -1;
}

void PlayerPrefsDialog::fill() {
    filling_ = true;
    table_->setRowCount(static_cast<int>(prefs_.size()));
    for (int r = 0; r < prefs_.size(); ++r) {
        const PlayerPref& p = prefs_[r];
        auto* name = new QTableWidgetItem(p.name);
        name->setFlags(name->flags() & ~Qt::ItemIsEditable);
        name->setToolTip(p.valueName);
        const bool changed = pending_.contains(r);
        auto* value = new QTableWidgetItem(changed ? pending_.value(r) : p.value);
        value->setData(Qt::UserRole, r);
        if (p.kind == PlayerPref::Kind::Bytes) {
            value->setFlags(value->flags() & ~Qt::ItemIsEditable);
            value->setToolTip(tr("MMOD can't change this kind of value."));
        }
        auto* kind = new QTableWidgetItem(kindName(p.kind));
        kind->setFlags(kind->flags() & ~Qt::ItemIsEditable);
        if (changed) {
            for (auto* item : {name, value, kind}) {
                QFont bold = item->font();
                bold.setBold(true);
                item->setFont(bold);
            }
        }
        table_->setItem(r, 0, name);
        table_->setItem(r, 1, value);
        table_->setItem(r, 2, kind);
    }
    filling_ = false;
    saveButton_->setEnabled(modified());
    filter();
}

void PlayerPrefsDialog::filter() {
    const QString f = filter_->text().trimmed();
    for (int r = 0; r < table_->rowCount(); ++r) {
        table_->setRowHidden(r, !f.isEmpty() && !table_->item(r, 0)->text().contains(f, Qt::CaseInsensitive) &&
                                    !table_->item(r, 1)->text().contains(f, Qt::CaseInsensitive));
    }
}

bool PlayerPrefsDialog::setPending(int index, const QString& text, QString* error) {
    if (index < 0 || index >= prefs_.size()) return false;
    const PlayerPref& p = prefs_[index];
    // Checked now, written on Save.
    bool ok = true;
    switch (p.kind) {
    case PlayerPref::Kind::Whole: {
        const qint64 v = text.trimmed().toLongLong(&ok);
        ok = ok && v >= std::numeric_limits<qint32>::min() && v <= std::numeric_limits<qint32>::max();
        if (!ok && error) *error = tr("%1 holds a whole number (from -2147483648 to 2147483647).").arg(p.name);
        break;
    }
    case PlayerPref::Kind::Number:
        text.trimmed().toDouble(&ok);
        if (!ok && error) *error = tr("%1 holds a number.").arg(p.name);
        break;
    case PlayerPref::Kind::Text: break;
    case PlayerPref::Kind::Bytes:
        ok = false;
        if (error) *error = tr("MMOD can't change this kind of value.");
        break;
    }
    if (!ok) return false;
    if (text == p.value) {
        pending_.remove(index);
    } else {
        pending_.insert(index, text);
    }
    if (!filling_) {
        QMetaObject::invokeMethod(this, [this] { fill(); }, Qt::QueuedConnection);
    }
    saveButton_->setEnabled(modified());
    status_->setText(modified() ? tr("%n change(s) to save.", nullptr, static_cast<int>(pending_.size())) : QString());
    return true;
}

bool PlayerPrefsDialog::save(QString* error) {
    if (pending_.isEmpty()) return true;
    // All the game's values as they are now, before any is changed.
    const QString file = QDir(player_prefs_backup_folder())
                             .filePath(safeFileName(QString(game_).replace(QLatin1Char('\\'), QStringLiteral(" - "))) +
                                       QDateTime::currentDateTime().toString(QStringLiteral(" yyyy-MM-dd HH-mm-ss-zzz")) +
                                       QStringLiteral(".json"));
    const auto now = read_player_prefs(key(), error);
    if (!now || !save_player_prefs_backup(key(), *now, file, error)) return false;
    lastBackup_ = file;
    for (auto it = pending_.cbegin(); it != pending_.cend(); ++it) {
        if (!write_player_pref(key(), prefs_[it.key()], it.value(), error)) return false;
    }
    return openGame(game_, error);
}

void PlayerPrefsDialog::closeEvent(QCloseEvent* event) {
    if (modified()) {
        const auto answer = QMessageBox::question(this, windowTitle(), tr("Save your changes?"),
                                                  QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel);
        if (answer == QMessageBox::Cancel) {
            event->ignore();
            return;
        }
        if (answer == QMessageBox::Save) {
            QString error;
            if (!save(&error)) {
                QMessageBox::warning(this, windowTitle(), error);
                event->ignore();
                return;
            }
        }
    }
    QDialog::closeEvent(event);
}

}  // namespace mmod::app
