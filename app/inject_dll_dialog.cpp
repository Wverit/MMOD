#include "inject_dll_dialog.hpp"

#include <QCheckBox>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QFormLayout>
#include <QLabel>
#include <QLocale>
#include <QPushButton>
#include <QStyle>
#include <QUrl>
#include <QVBoxLayout>

namespace mmod::app {
namespace {

QLabel* wrapped(const QString& text, const QString& name = {}) {
    auto* label = new QLabel(text);
    label->setWordWrap(true);
    label->setTextFormat(Qt::PlainText);  // file names and download addresses come from the file
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    if (!name.isEmpty()) label->setObjectName(name);
    return label;
}

}  // namespace

InjectDllDialog::InjectDllDialog(const QString& path, const QString& gameName, bool game64, QWidget* parent)
    : QDialog(parent), path_(path), check_(mmod::check_dll(path.toStdWString())) {
    setObjectName(QStringLiteral("injectDllDialog"));
    setWindowTitle(tr("Inject a DLL"));
    auto* layout = new QVBoxLayout(this);

    auto* warning = wrapped(
        tr("<b>A DLL is a program.</b> Once it's in %1 it runs with the same rights as you: it can read and "
           "change your files, install other programs or take your passwords, like anything else you run.<br><br>"
           "MMOD hasn't scanned this file and can't tell whether it's safe. Only load DLLs from people you trust, "
           "and only into single-player games.")
            .arg(gameName.toHtmlEscaped()));
    warning->setTextFormat(Qt::RichText);
    warning->setObjectName(QStringLiteral("injectDllWarning"));
    layout->addWidget(warning);

    auto* form = new QFormLayout;
    form->addRow(tr("File:"), wrapped(QFileInfo(path).fileName(), QStringLiteral("injectDllFile")));
    form->addRow(tr("Folder:"), wrapped(QDir::toNativeSeparators(QFileInfo(path).absolutePath())));

    QString blocking;
    if (!check_.problem.empty()) {
        blocking = QString::fromStdString(check_.problem);
    } else {
        form->addRow(tr("Size:"), wrapped(QLocale().formattedDataSize(static_cast<qint64>(check_.size))));
        const QString kind = check_.is_64bit ? tr("64-bit") : tr("32-bit");
        if (check_.is_64bit == game64) {
            form->addRow(tr("Kind:"), wrapped(tr("%1, the same as the game").arg(kind), QStringLiteral("injectDllKind")));
        } else {
            form->addRow(tr("Kind:"), wrapped(tr("%1, but the game is %2").arg(kind, game64 ? tr("64-bit") : tr("32-bit")),
                                               QStringLiteral("injectDllKind")));
            blocking = tr("Windows can only load a DLL into a game of the same kind (32-bit or 64-bit).");
        }

        QString signature;
        switch (check_.signature) {
        case mmod::DllSignature::Unsigned:
            signature = tr("Not signed. Most mod DLLs aren't, so this alone doesn't mean it's unsafe.");
            break;
        case mmod::DllSignature::Signed:
            signature = tr("Signed by %1. A signature says who made the file, not that it's safe.")
                            .arg(QString::fromStdString(check_.signer));
            break;
        case mmod::DllSignature::Unverified:
            signature = tr("Signed, but the publisher can't be confirmed (%1). Treat it like an unsigned file.")
                            .arg(QString::fromStdString(check_.signer));
            break;
        case mmod::DllSignature::Bad:
            signature = tr("<b>The signature doesn't hold up:</b> %1. Be very careful with this file.")
                            .arg(QString::fromStdString(check_.signer).toHtmlEscaped());
            break;
        }
        auto* signatureLabel = wrapped(signature, QStringLiteral("injectDllSignature"));
        signatureLabel->setTextFormat(check_.signature == mmod::DllSignature::Bad ? Qt::RichText : Qt::PlainText);
        form->addRow(tr("Signature:"), signatureLabel);

        QString origin;
        if (check_.downloaded) {
            origin = check_.downloaded_from.empty()
                         ? tr("Downloaded from the internet (Windows marked it).")
                         : tr("Downloaded from %1 (Windows marked it).").arg(QString::fromStdString(check_.downloaded_from));
        } else {
            origin = tr("Not marked as downloaded. (Files from zips or other programs often aren't marked, "
                        "so this doesn't prove where it came from.)");
        }
        form->addRow(tr("Origin:"), wrapped(origin, QStringLiteral("injectDllOrigin")));

        const QString hash = QString::fromStdString(check_.sha256);
        auto* hashLabel = wrapped(hash, QStringLiteral("injectDllHash"));
        hashLabel->setFont(QFont(QStringLiteral("Consolas")));
        form->addRow(tr("SHA-256:"), hashLabel);
        auto* lookup = new QLabel(
            tr("<a href=\"https://www.virustotal.com/gui/file/%1\">Look it up on VirusTotal</a>: this sends only "
               "the SHA-256 above, never the file. \"Not found\" means nobody has checked it there, not that it's safe.")
                .arg(hash));
        lookup->setObjectName(QStringLiteral("injectDllLookup"));
        lookup->setWordWrap(true);
        lookup->setTextFormat(Qt::RichText);
        lookup->setTextInteractionFlags(Qt::TextBrowserInteraction);
        lookup->setOpenExternalLinks(true);
        form->addRow(QString(), lookup);
    }
    layout->addLayout(form);

    usable_ = blocking.isEmpty();
    if (!usable_) {
        auto* problem = wrapped(tr("<b>Can't load this file:</b> %1").arg(blocking.toHtmlEscaped()),
                                QStringLiteral("injectDllProblem"));
        problem->setTextFormat(Qt::RichText);
        layout->addWidget(problem);
    }

    trust_ = new QCheckBox(tr("I trust where this DLL came from, and %1 is a single-player game").arg(gameName));
    trust_->setObjectName(QStringLiteral("injectDllTrust"));
    trust_->setEnabled(usable_);
    layout->addWidget(trust_);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    inject_ = buttons->addButton(tr("Inject"), QDialogButtonBox::AcceptRole);
    inject_->setObjectName(QStringLiteral("injectDllButton"));
    inject_->setEnabled(false);
    buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
    connect(trust_, &QCheckBox::toggled, inject_, [this](bool on) { inject_->setEnabled(on && usable_); });
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
    resize(560, sizeHint().height());
}

}  // namespace mmod::app
