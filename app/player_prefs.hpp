#pragma once

#include <QByteArray>
#include <QDialog>
#include <QHash>
#include <QString>
#include <QVector>

#include <optional>

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;

namespace mmod::app {

// Unity's PlayerPrefs on Windows: values under HKEY_CURRENT_USER\Software\<company>\<product>,
// each named <key>_h<number>. Whole numbers are 4-byte DWORDs, decimals 8-byte doubles kept as a
// DWORD, text UTF-8 with a zero at the end as binary.
struct PlayerPref {
    enum class Kind { Whole, Number, Text, Bytes };
    QString name;       // as the game names it (without _h<number>)
    QString valueName;  // the registry value's own name
    Kind kind = Kind::Bytes;
    QString value;      // as shown
    quint32 regType = 0;
    QByteArray raw;     // the registry value's bytes
};

// The games with PlayerPrefs under HKCU\<base> ("Company\Product" each, sorted).
QStringList player_prefs_games(const QString& base = QStringLiteral("Software"));
// key: under HKCU, e.g. Software\Company\Product.
std::optional<QVector<PlayerPref>> read_player_prefs(const QString& key, QString* error = nullptr);
// The new value for one, as typed (a whole number stays whole). Writes the registry.
bool write_player_pref(const QString& key, const PlayerPref& pref, const QString& text, QString* error = nullptr);
// A copy of all of them in a file, and putting them back from one.
bool save_player_prefs_backup(const QString& key, const QVector<PlayerPref>& prefs, const QString& file,
                              QString* error = nullptr);
int restore_player_prefs_backup(const QString& key, const QString& file, QString* error = nullptr);
QString player_prefs_backup_folder();

// Tools > Edit Unity PlayerPrefs: pick a game, change its values, Save (a backup of all its
// values first), Put back from a backup.
class PlayerPrefsDialog final : public QDialog {
    Q_OBJECT

public:
    explicit PlayerPrefsDialog(QWidget* parent = nullptr, const QString& base = QStringLiteral("Software"));

    bool openGame(const QString& companyProduct, QString* error = nullptr);
    const QVector<PlayerPref>& prefs() const { return prefs_; }
    int prefIndex(const QString& name) const;
    // A change waiting for Save, as typed.
    bool setPending(int index, const QString& text, QString* error = nullptr);
    bool save(QString* error = nullptr);  // writes the changes (a backup of everything first)
    QString lastBackup() const { return lastBackup_; }
    bool modified() const { return !pending_.isEmpty(); }

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    void fill();
    void filter();
    QString key() const;

    QString base_;
    QString game_;
    QVector<PlayerPref> prefs_;
    QHash<int, QString> pending_;
    QString lastBackup_;
    bool filling_ = false;

    QComboBox* games_ = nullptr;
    QLineEdit* filter_ = nullptr;
    QTableWidget* table_ = nullptr;
    QLabel* status_ = nullptr;
    QPushButton* saveButton_ = nullptr;
};

}  // namespace mmod::app
