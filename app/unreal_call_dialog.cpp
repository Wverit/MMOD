#include "unreal_call_dialog.hpp"

#include <QComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>

namespace mmod::app {

UnrealCallDialog::UnrealCallDialog(const QString& objectName, std::vector<mmod::unreal::UFunctionInfo> functions,
                                   Caller caller, QWidget* parent)
    : QDialog(parent), functions_(std::move(functions)), caller_(std::move(caller)) {
    setObjectName(QStringLiteral("unrealCallDialog"));
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowTitle(tr("Call a function on %1").arg(objectName));
    auto* layout = new QVBoxLayout(this);
    auto* intro = new QLabel(tr("Runs one of %1's functions in the game, through the engine, as the game's own code "
                                "would. What it does can't be undone, so prefer functions the game uses for this "
                                "(SetHealth, AddItem) or ones that only read.")
                                 .arg(objectName.toHtmlEscaped()));
    intro->setWordWrap(true);
    layout->addWidget(intro);
    filter_ = new QLineEdit;
    filter_->setObjectName(QStringLiteral("unrealCallFilter"));
    filter_->setPlaceholderText(tr("Find a function, e.g. Health"));
    filter_->setClearButtonEnabled(true);
    function_ = new QComboBox;
    function_->setObjectName(QStringLiteral("unrealCallFunction"));
    signature_ = new QLabel;
    signature_->setObjectName(QStringLiteral("unrealCallSignature"));
    signature_->setWordWrap(true);
    signature_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(filter_);
    layout->addWidget(function_);
    layout->addWidget(signature_);
    params_ = new QFormLayout;
    layout->addLayout(params_);
    auto* row = new QHBoxLayout;
    result_ = new QLabel;
    result_->setObjectName(QStringLiteral("unrealCallResult"));
    result_->setWordWrap(true);
    result_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    call_ = new QPushButton(tr("Call"));
    call_->setObjectName(QStringLiteral("unrealCallButton"));
    row->addWidget(result_, 1);
    row->addWidget(call_);
    layout->addLayout(row);
    layout->addStretch();

    connect(filter_, &QLineEdit::textChanged, this, &UnrealCallDialog::fillFunctions);
    connect(function_, &QComboBox::currentIndexChanged, this, &UnrealCallDialog::showParameters);
    connect(call_, &QPushButton::clicked, this, &UnrealCallDialog::call);
    fillFunctions();
    resize(620, 320);
}

void UnrealCallDialog::fillFunctions() {
    const QString text = filter_->text().trimmed();
    function_->blockSignals(true);
    function_->clear();
    for (int i = 0; i < static_cast<int>(functions_.size()); ++i) {
        const auto& f = functions_[static_cast<std::size_t>(i)];
        const QString name = QString::fromStdString(f.name);
        if (!text.isEmpty() && !name.contains(text, Qt::CaseInsensitive)) continue;
        function_->addItem(QStringLiteral("%1   (%2)").arg(name, QString::fromStdString(f.owner)), i);
    }
    function_->blockSignals(false);
    showParameters();
}

void UnrealCallDialog::showParameters() {
    while (params_->rowCount() > 0) params_->removeRow(0);
    inputs_.clear();
    result_->clear();
    const QVariant index = function_->currentData();
    call_->setEnabled(index.isValid());
    if (!index.isValid()) {
        signature_->setText(tr("No function matches."));
        return;
    }
    const auto& f = functions_[static_cast<std::size_t>(index.toInt())];
    signature_->setText((f.is_static ? tr("static ") : QString()) + QString::fromStdString(f.signature()));
    for (const auto& p : f.params) {
        if (!p.input) continue;
        auto* edit = new QLineEdit;
        edit->setObjectName(QStringLiteral("unrealCallArg_") + QString::fromStdString(p.name));
        QString hint = QString::fromStdString(p.type);
        if (p.type == "BoolProperty") hint = tr("true or false");
        else if (p.type == "StructProperty") hint = tr("numbers, e.g. 1,2,3");
        else if (p.type == "ObjectProperty" || p.type == "ClassProperty") hint = tr("object:N, an address, or null");
        else if (p.type == "StrProperty") hint = tr("text");
        else if (p.type == "FloatProperty" || p.type == "DoubleProperty") hint = tr("a number, e.g. 1.5");
        else if (p.property.enum_type) hint = tr("a value's name or number");
        else hint = tr("a whole number");
        edit->setPlaceholderText(hint);
        params_->addRow(QString::fromStdString(p.name) + QLatin1Char(':'), edit);
        inputs_ << edit;
    }
}

bool UnrealCallDialog::choose(const QString& function) {
    filter_->clear();
    for (int i = 0; i < function_->count(); ++i) {
        const auto& f = functions_[static_cast<std::size_t>(function_->itemData(i).toInt())];
        if (QString::fromStdString(f.name).compare(function, Qt::CaseInsensitive) == 0) {
            function_->setCurrentIndex(i);
            showParameters();
            return true;
        }
    }
    return false;
}

void UnrealCallDialog::setArguments(const QStringList& arguments) {
    for (int i = 0; i < inputs_.size() && i < arguments.size(); ++i) inputs_[i]->setText(arguments[i]);
}

QString UnrealCallDialog::call() {
    const QVariant index = function_->currentData();
    if (!index.isValid()) return {};
    std::vector<std::string> args;
    for (auto* e : inputs_) args.push_back(e->text().trimmed().toStdString());
    QString error;
    const auto result = caller_(functions_[static_cast<std::size_t>(index.toInt())], args, &error);
    const QString text = !result ? tr("Didn't run: %1").arg(error)
                         : result->empty() ? tr("Ran.")
                                           : tr("Ran and gave back: %1").arg(QString::fromStdString(*result));
    result_->setText(text);
    return text;
}

}  // namespace mmod::app
