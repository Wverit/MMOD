#pragma once

#include <QJsonArray>
#include <QList>
#include <QWidget>

#include <memory>

#include <mmod/core/autoassembler.hpp>

class QLabel;
class QListWidget;
class QListWidgetItem;
class QPlainTextEdit;
class QPushButton;

namespace mmod::app {

// The Scripts tab: Auto Assembler scripts (code injections and patches), each with a checkbox to
// enable ([ENABLE] part) or disable ([DISABLE] part) it. Scripts are kept in the project file;
// they always load disabled.
class ScriptsPanel final : public QWidget {
    Q_OBJECT

public:
    struct Script {
        QString name;
        QString text;
        bool enabled = false;
    };

    explicit ScriptsPanel(QWidget* parent = nullptr);

    void setProcess(mmod::Process* process, const mmod::ModuleMap& modules);
    void setModules(const mmod::ModuleMap& modules);
    // The Auto Assembler for the attached game (shared with agents), or null when detached.
    std::shared_ptr<mmod::AutoAssembler> assembler() const { return assembler_; }

    // Scripts.
    QString addScript(const QString& name, const QString& text);  // returns the (unique) name used
    bool removeScript(const QString& name);
    QList<Script> scripts() const { return scripts_; }
    bool setText(const QString& name, const QString& text);
    // Runs the [ENABLE] or [DISABLE] part; on failure *error has the problem (with its line).
    bool setEnabled(const QString& name, bool enabled, QString* error = nullptr);
    bool isEnabled(const QString& name) const;
    // Checks a script without changing the game (parses, assembles, checks asserts).
    bool check(const QString& name, QString* report = nullptr);
    // A new code injection script for the instruction at `address` (AOB: found by bytes).
    QString createInjection(mmod::Address address, bool aob, QString* error = nullptr);
    // A script an agent ran (shown in the list with its state).
    void noteAgentScript(const QString& name, const QString& text, bool enabled);
    void select(const QString& name);

    QJsonArray scriptsJson() const;
    void loadScriptsJson(const QJsonArray& json);

signals:
    void scriptsChanged();  // added, removed or edited (the project has unsaved changes)
    void logMessage(const QString& message);

private:
    int indexOf(const QString& name) const;
    void fillList();
    void showSelected();
    void saveEditor();
    void report(const mmod::ScriptResult& result, const QString& what);
    void updateControls();

    mmod::Process* process_ = nullptr;
    mmod::ModuleMap modules_;
    std::shared_ptr<mmod::AutoAssembler> assembler_;
    QList<Script> scripts_;
    QString current_;
    bool filling_ = false;

    QListWidget* list_ = nullptr;
    QPlainTextEdit* editor_ = nullptr;
    QPlainTextEdit* log_ = nullptr;
    QLabel* status_ = nullptr;
    QPushButton* newButton_ = nullptr;
    QPushButton* deleteButton_ = nullptr;
    QPushButton* checkButton_ = nullptr;
    QPushButton* toggleButton_ = nullptr;
};

}  // namespace mmod::app
