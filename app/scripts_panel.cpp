#include "scripts_panel.hpp"

#include <QApplication>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSplitter>
#include <QSyntaxHighlighter>
#include <QTextBlock>
#include <QVBoxLayout>

#include "format.hpp"
#include "theme.hpp"

namespace mmod::app {
namespace {

const char* kNewScript =
    "{ A new script. Right-click an instruction in the Memory tab for a code injection template. }\n"
    "[ENABLE]\n"
    "\n"
    "[DISABLE]\n";

// Colours sections, directives, comments and numbers.
class ScriptHighlighter final : public QSyntaxHighlighter {
public:
    explicit ScriptHighlighter(QTextDocument* doc) : QSyntaxHighlighter(doc) {}

protected:
    void highlightBlock(const QString& text) override {
        const QPalette pal = QApplication::palette();
        QTextCharFormat section;
        section.setForeground(staticAddressColor(pal));
        section.setFontWeight(QFont::Bold);
        QTextCharFormat directive;
        directive.setForeground(pal.color(QPalette::Link));
        QTextCharFormat comment;
        comment.setForeground(pal.color(QPalette::PlaceholderText));
        QTextCharFormat label;
        label.setFontWeight(QFont::Bold);

        static const QRegularExpression sectionRe(QStringLiteral(R"(^\s*\[(ENABLE|DISABLE)\]\s*$)"),
                                                  QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression directiveRe(
            QStringLiteral(R"(\b(alloc|dealloc|label|define|registersymbol|unregistersymbol|aobscan|aobscanmodule|assert|readmem|db|dw|dd|dq)\b)"),
            QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression labelRe(QStringLiteral(R"(^\s*[^\s]+:\s*$)"));
        if (sectionRe.match(text).hasMatch()) {
            setFormat(0, static_cast<int>(text.size()), section);
            return;
        }
        if (labelRe.match(text).hasMatch()) setFormat(0, static_cast<int>(text.size()), label);
        for (auto it = directiveRe.globalMatch(text); it.hasNext();) {
            const auto m = it.next();
            setFormat(static_cast<int>(m.capturedStart()), static_cast<int>(m.capturedLength()), directive);
        }
        // { } comments can span lines: state 1 = inside one.
        int start = previousBlockState() == 1 ? 0 : -1;
        setCurrentBlockState(0);
        for (int i = 0; i < text.size(); ++i) {
            if (start < 0 && text[i] == QLatin1Char('/') && i + 1 < text.size() && text[i + 1] == QLatin1Char('/')) {
                setFormat(i, static_cast<int>(text.size()) - i, comment);
                return;
            }
            if (start < 0 && text[i] == QLatin1Char('{')) start = i;
            if (start >= 0 && text[i] == QLatin1Char('}')) {
                setFormat(start, i - start + 1, comment);
                start = -1;
            }
        }
        if (start >= 0) {
            setFormat(start, static_cast<int>(text.size()) - start, comment);
            setCurrentBlockState(1);
        }
    }
};

}  // namespace

ScriptsPanel::ScriptsPanel(QWidget* parent) : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);
    auto* hint = new QLabel(tr("Auto Assembler scripts: tick one to run its [ENABLE] part, untick to run [DISABLE]. "
                               "Numbers are hex unless written #decimal. Scripts are saved with the project and load "
                               "disabled."));
    hint->setWordWrap(true);
    hint->setForegroundRole(QPalette::PlaceholderText);
    layout->addWidget(hint);

    auto* splitter = new QSplitter(Qt::Horizontal, this);
    auto* left = new QWidget(this);
    auto* leftLayout = new QVBoxLayout(left);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    list_ = new QListWidget(this);
    list_->setObjectName(QStringLiteral("scriptsList"));
    leftLayout->addWidget(list_, 1);
    auto* listButtons = new QHBoxLayout;
    newButton_ = new QPushButton(tr("New"));
    newButton_->setObjectName(QStringLiteral("scriptNewButton"));
    deleteButton_ = new QPushButton(tr("Delete"));
    deleteButton_->setObjectName(QStringLiteral("scriptDeleteButton"));
    listButtons->addWidget(newButton_);
    listButtons->addWidget(deleteButton_);
    leftLayout->addLayout(listButtons);

    auto* right = new QWidget(this);
    auto* rightLayout = new QVBoxLayout(right);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    editor_ = new QPlainTextEdit(this);
    editor_->setObjectName(QStringLiteral("scriptEditor"));
    editor_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    editor_->setLineWrapMode(QPlainTextEdit::NoWrap);
    editor_->setTabStopDistance(editor_->fontMetrics().horizontalAdvance(QLatin1Char(' ')) * 2);
    new ScriptHighlighter(editor_->document());
    rightLayout->addWidget(editor_, 3);
    auto* buttons = new QHBoxLayout;
    checkButton_ = new QPushButton(tr("Check"));
    checkButton_->setObjectName(QStringLiteral("scriptCheckButton"));
    checkButton_->setToolTip(tr("Parse and assemble the script without changing the game"));
    toggleButton_ = new QPushButton(tr("Enable"));
    toggleButton_->setObjectName(QStringLiteral("scriptToggleButton"));
    status_ = new QLabel;
    status_->setObjectName(QStringLiteral("scriptStatus"));
    status_->setWordWrap(true);
    buttons->addWidget(checkButton_);
    buttons->addWidget(toggleButton_);
    buttons->addWidget(status_, 1);
    rightLayout->addLayout(buttons);
    log_ = new QPlainTextEdit(this);
    log_->setObjectName(QStringLiteral("scriptLog"));
    log_->setReadOnly(true);
    log_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    log_->setMaximumBlockCount(500);
    rightLayout->addWidget(log_, 1);

    splitter->addWidget(left);
    splitter->addWidget(right);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 4);
    layout->addWidget(splitter, 1);

    connect(newButton_, &QPushButton::clicked, this, [this] {
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("New script"), tr("Name:"), QLineEdit::Normal, tr("New script"), &ok);
        if (ok && !name.trimmed().isEmpty()) select(addScript(name.trimmed(), QString::fromLatin1(kNewScript)));
    });
    connect(deleteButton_, &QPushButton::clicked, this, [this] {
        if (current_.isEmpty()) return;
        if (isEnabled(current_)) {
            QMessageBox::information(this, tr("Delete script"), tr("Disable the script first."));
            return;
        }
        removeScript(current_);
    });
    connect(checkButton_, &QPushButton::clicked, this, [this] {
        saveEditor();
        check(current_);
    });
    connect(toggleButton_, &QPushButton::clicked, this, [this] {
        saveEditor();
        QString error;
        if (!setEnabled(current_, !isEnabled(current_), &error)) QMessageBox::warning(this, tr("Script"), error);
    });
    connect(list_, &QListWidget::currentRowChanged, this, [this](int row) {
        if (filling_) return;
        saveEditor();
        current_ = row >= 0 && row < scripts_.size() ? scripts_[row].name : QString();
        showSelected();
    });
    connect(list_, &QListWidget::itemChanged, this, [this](QListWidgetItem* item) {
        if (filling_) return;
        const int row = list_->row(item);
        if (row < 0 || row >= scripts_.size()) return;
        const bool wanted = item->checkState() == Qt::Checked;
        if (wanted == scripts_[row].enabled) return;
        saveEditor();
        QString error;
        if (!setEnabled(scripts_[row].name, wanted, &error)) QMessageBox::warning(this, tr("Script"), error);
    });
    connect(editor_, &QPlainTextEdit::textChanged, this, [this] {
        if (filling_ || current_.isEmpty()) return;
        const int i = indexOf(current_);
        if (i >= 0 && scripts_[i].text != editor_->toPlainText()) {
            scripts_[i].text = editor_->toPlainText();
            emit scriptsChanged();
        }
    });
    updateControls();
}

int ScriptsPanel::indexOf(const QString& name) const {
    for (int i = 0; i < scripts_.size(); ++i) {
        if (scripts_[i].name.compare(name, Qt::CaseInsensitive) == 0) return i;
    }
    return -1;
}

void ScriptsPanel::setProcess(mmod::Process* process, const mmod::ModuleMap& modules) {
    // Scripts enabled in the old game stay active there (until it restarts); here they're off.
    QStringList stillActive;
    for (auto& s : scripts_) {
        if (s.enabled) stillActive << s.name;
        s.enabled = false;
    }
    if (!stillActive.isEmpty()) {
        emit logMessage(tr("Detached with these scripts still active in the game (until it restarts): %1.")
                            .arg(stillActive.join(QStringLiteral(", "))));
    }
    process_ = process;
    modules_ = modules;
    assembler_ = process ? std::make_shared<mmod::AutoAssembler>(*process) : nullptr;
    if (assembler_) assembler_->set_modules(modules);
    fillList();
    updateControls();
}

void ScriptsPanel::setModules(const mmod::ModuleMap& modules) {
    modules_ = modules;
    if (assembler_) assembler_->set_modules(modules);
}

QString ScriptsPanel::addScript(const QString& name, const QString& text) {
    QString unique = name;
    for (int n = 2; indexOf(unique) >= 0; ++n) unique = QStringLiteral("%1 (%2)").arg(name).arg(n);
    scripts_.append({unique, text, false});
    fillList();
    emit scriptsChanged();
    return unique;
}

bool ScriptsPanel::removeScript(const QString& name) {
    const int i = indexOf(name);
    if (i < 0 || scripts_[i].enabled) return false;
    scripts_.removeAt(i);
    if (current_.compare(name, Qt::CaseInsensitive) == 0) current_.clear();
    fillList();
    showSelected();
    emit scriptsChanged();
    return true;
}

bool ScriptsPanel::setText(const QString& name, const QString& text) {
    const int i = indexOf(name);
    if (i < 0) return false;
    scripts_[i].text = text;
    if (current_.compare(name, Qt::CaseInsensitive) == 0) showSelected();
    emit scriptsChanged();
    return true;
}

bool ScriptsPanel::isEnabled(const QString& name) const {
    const int i = indexOf(name);
    return i >= 0 && scripts_[i].enabled;
}

void ScriptsPanel::report(const mmod::ScriptResult& result, const QString& what) {
    for (const auto& line : result.log) log_->appendPlainText(QString::fromStdString(line));
    if (result.ok) {
        status_->setStyleSheet({});
        status_->setText(what);
        log_->appendPlainText(what);
        return;
    }
    QString text = QString::fromStdString(result.error);
    if (result.line > 0) text = tr("Line %1: %2").arg(result.line).arg(text);
    status_->setStyleSheet(QStringLiteral("color: #e5534b;"));
    status_->setText(text);
    log_->appendPlainText(text);
    // Put the cursor on the line with the problem.
    if (result.line > 0) {
        const QTextBlock block = editor_->document()->findBlockByNumber(result.line - 1);
        if (block.isValid()) {
            QTextCursor cursor(block);
            cursor.select(QTextCursor::LineUnderCursor);
            editor_->setTextCursor(cursor);
        }
    }
}

bool ScriptsPanel::setEnabled(const QString& name, bool enabled, QString* error) {
    const int i = indexOf(name);
    if (i < 0 || !assembler_) {
        if (error) *error = tr("Attach to a game first.");
        return false;
    }
    if (scripts_[i].enabled == enabled) return true;
    const auto result = assembler_->run(scripts_[i].text.toStdString(),
                                        enabled ? mmod::ScriptSection::Enable : mmod::ScriptSection::Disable,
                                        scripts_[i].name.toStdString());
    if (current_.compare(name, Qt::CaseInsensitive) != 0) select(name);
    report(result, enabled ? tr("%1 enabled.").arg(scripts_[i].name) : tr("%1 disabled.").arg(scripts_[i].name));
    if (!result.ok) {
        if (error) {
            *error = result.line > 0 ? tr("Line %1: %2").arg(result.line).arg(QString::fromStdString(result.error))
                                     : QString::fromStdString(result.error);
        }
        fillList();  // undo the checkbox
        return false;
    }
    scripts_[i].enabled = enabled;
    emit logMessage(enabled ? tr("Enabled the script %1.").arg(scripts_[i].name) : tr("Disabled the script %1.").arg(scripts_[i].name));
    fillList();
    updateControls();
    return true;
}

bool ScriptsPanel::check(const QString& name, QString* report_) {
    const int i = indexOf(name);
    if (i < 0 || !assembler_) return false;
    // Check the part that would run next.
    const bool enabling = !scripts_[i].enabled;
    const auto result = assembler_->run(scripts_[i].text.toStdString(),
                                        enabling ? mmod::ScriptSection::Enable : mmod::ScriptSection::Disable,
                                        scripts_[i].name.toStdString(), true);
    QString what;
    if (result.ok) {
        std::size_t bytes = 0;
        for (const auto& w : result.writes) bytes += w.bytes.size();
        what = tr("Looks good: the %1 part would write %2 bytes in %3 place(s).")
                   .arg(enabling ? QStringLiteral("[ENABLE]") : QStringLiteral("[DISABLE]"))
                   .arg(bytes)
                   .arg(result.writes.size());
    }
    report(result, what);
    if (report_) *report_ = result.ok ? what : status_->text();
    return result.ok;
}

QString ScriptsPanel::createInjection(mmod::Address address, bool aob, QString* error) {
    if (!process_) return {};
    std::string problem;
    const auto text = mmod::injection_template(*process_, modules_, address, aob, &problem);
    if (!text) {
        if (error) *error = QString::fromStdString(problem);
        return {};
    }
    QString where = formatAddress(address);
    if (const auto* m = modules_.find(address)) where = formatModuleOffset(QString::fromStdWString(m->name), address - m->base);
    const QString name = addScript((aob ? tr("AOB injection at %1") : tr("Injection at %1")).arg(where), QString::fromStdString(*text));
    select(name);
    return name;
}

void ScriptsPanel::noteAgentScript(const QString& name, const QString& text, bool enabled) {
    int i = indexOf(name);
    if (i < 0) {
        scripts_.append({name, text, enabled});
        i = static_cast<int>(scripts_.size()) - 1;
    } else {
        scripts_[i].text = text;
        scripts_[i].enabled = enabled;
    }
    fillList();
    select(scripts_[i].name);
    emit scriptsChanged();
}

void ScriptsPanel::select(const QString& name) {
    const int i = indexOf(name);
    if (i < 0) return;
    saveEditor();
    current_ = scripts_[i].name;
    filling_ = true;
    list_->setCurrentRow(i);
    filling_ = false;
    showSelected();
}

void ScriptsPanel::fillList() {
    filling_ = true;
    list_->clear();
    for (const auto& s : scripts_) {
        auto* item = new QListWidgetItem(s.name, list_);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(s.enabled ? Qt::Checked : Qt::Unchecked);
    }
    const int i = indexOf(current_);
    if (i >= 0) list_->setCurrentRow(i);
    filling_ = false;
    updateControls();
}

void ScriptsPanel::showSelected() {
    filling_ = true;
    const int i = indexOf(current_);
    editor_->setPlainText(i >= 0 ? scripts_[i].text : QString());
    editor_->setEnabled(i >= 0);
    filling_ = false;
    status_->clear();
    updateControls();
}

void ScriptsPanel::saveEditor() {
    const int i = indexOf(current_);
    if (i >= 0 && scripts_[i].text != editor_->toPlainText() && editor_->isEnabled()) {
        scripts_[i].text = editor_->toPlainText();
        emit scriptsChanged();
    }
}

void ScriptsPanel::updateControls() {
    const int i = indexOf(current_);
    const bool attached = assembler_ != nullptr;
    deleteButton_->setEnabled(i >= 0 && !scripts_[i].enabled);
    checkButton_->setEnabled(i >= 0 && attached);
    toggleButton_->setEnabled(i >= 0 && attached);
    toggleButton_->setText(i >= 0 && scripts_[i].enabled ? tr("Disable") : tr("Enable"));
}

QJsonArray ScriptsPanel::scriptsJson() const {
    QJsonArray out;
    for (const auto& s : scripts_) out.append(QJsonObject{{"name", s.name}, {"text", s.text}});
    return out;
}

void ScriptsPanel::loadScriptsJson(const QJsonArray& json) {
    // Keep scripts that are enabled right now (their [DISABLE] part is still needed).
    QList<Script> kept;
    for (const auto& s : scripts_) {
        if (s.enabled) kept.append(s);
    }
    scripts_ = kept;
    for (const auto& v : json) {
        const QJsonObject o = v.toObject();
        const QString name = o.value("name").toString();
        if (name.isEmpty() || indexOf(name) >= 0) continue;
        scripts_.append({name, o.value("text").toString(), false});
    }
    current_ = scripts_.isEmpty() ? QString() : scripts_.front().name;
    fillList();
    showSelected();
}

}  // namespace mmod::app
