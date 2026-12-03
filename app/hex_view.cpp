#include "hex_view.hpp"

#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDateTime>
#include <QFontDatabase>
#include <QInputDialog>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QMessageBox>
#include <QPainter>
#include <QScrollBar>
#include <QTimer>

#include <algorithm>

#include "format.hpp"
#include "theme.hpp"

namespace mmod::app {
namespace {

constexpr int kBytesPerRow = 16;
constexpr qint64 kHighlightMs = 1500;
// Columns, in characters: "0x00007FF6528A0000  " + 16 x "00 " + " " + 16 text chars.
constexpr int kAddressChars = 18;
constexpr int kHexStart = kAddressChars + 2;
constexpr int kTextStart = kHexStart + kBytesPerRow * 3 + 1;

}  // namespace

HexView::HexView(QWidget* parent) : QAbstractScrollArea(parent) {
    setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    setFocusPolicy(Qt::StrongFocus);
    verticalScrollBar()->setRange(0, 2 * kRange);
    verticalScrollBar()->setValue(kRange);
    connect(verticalScrollBar(), &QScrollBar::valueChanged, this, &HexView::scrolled);
    timer_ = new QTimer(this);
    timer_->setInterval(250);
    connect(timer_, &QTimer::timeout, this, &HexView::refresh);
}

void HexView::setProcess(const mmod::Process* process, const mmod::ModuleMap& modules) {
    process_ = process;
    modules_ = modules;
    data_.clear();
    if (process_) {
        timer_->start();
    } else {
        timer_->stop();
    }
    refresh();
}

int HexView::lineHeight() const {
    return fontMetrics().height() + 2;
}

int HexView::charWidth() const {
    return fontMetrics().horizontalAdvance(QLatin1Char('0'));
}

QSize HexView::minimumSizeHint() const {
    const int width = 8 + (kTextStart + kBytesPerRow + 1) * charWidth() + verticalScrollBar()->sizeHint().width() + 2 * frameWidth();
    return {width, 10 * lineHeight()};
}

int HexView::rows() const {
    return std::max(1, viewport()->height() / lineHeight());
}

void HexView::goTo(mmod::Address address) {
    anchor_ = address & ~mmod::Address{0xF};
    // Show a few rows above it for context.
    const mmod::Address above = std::min<mmod::Address>(anchor_, 4 * kBytesPerRow);
    anchor_ -= above;
    {
        const QSignalBlocker block(verticalScrollBar());
        verticalScrollBar()->setValue(kRange);
    }
    top_ = anchor_;
    data_.clear();
    select(address);
    refresh();
}

void HexView::scrolled(int value) {
    const qint64 rowsFromAnchor = static_cast<qint64>(value) - kRange;
    top_ = anchor_ + static_cast<mmod::Address>(rowsFromAnchor * kBytesPerRow);
    data_.clear();
    refresh();
}

void HexView::select(mmod::Address address) {
    selected_ = address;
    emit selectionChanged(address);
    viewport()->update();
}

void HexView::refresh() {
    const int count = rows() * kBytesPerRow;
    QByteArray now(count, '\0');
    QVector<bool> readable(count, false);
    if (process_) {
        // Read page by page so one unreadable page doesn't blank the rest.
        for (int offset = 0; offset < count;) {
            const mmod::Address at = top_ + static_cast<mmod::Address>(offset);
            const int chunk = std::min<int>(count - offset, static_cast<int>(0x1000 - (at & 0xFFF)));
            if (process_->read(at, now.data() + offset, static_cast<std::size_t>(chunk)) == static_cast<std::size_t>(chunk)) {
                std::fill(readable.begin() + offset, readable.begin() + offset + chunk, true);
            }
            offset += chunk;
        }
    }
    const qint64 ms = QDateTime::currentMSecsSinceEpoch();
    if (changedAt_.size() != count || data_.size() != count) {
        changedAt_ = QVector<qint64>(count, 0);
    } else {
        for (int i = 0; i < count; ++i) {
            if (readable[i] && readable_.value(i) && now[i] != data_[i]) changedAt_[i] = ms;
        }
    }
    data_ = now;
    readable_ = readable;
    viewport()->update();
}

void HexView::resizeEvent(QResizeEvent* event) {
    QAbstractScrollArea::resizeEvent(event);
    data_.clear();
    refresh();
}

void HexView::paintEvent(QPaintEvent*) {
    QPainter painter(viewport());
    const QPalette pal = palette();
    painter.fillRect(viewport()->rect(), pal.base());
    painter.setFont(font());
    const int lh = lineHeight();
    const int cw = charWidth();
    const int ascent = fontMetrics().ascent() + 1;
    const qint64 ms = QDateTime::currentMSecsSinceEpoch();
    const QColor dim = pal.color(QPalette::PlaceholderText);
    const QColor changed = changedValueColor(pal);
    const QColor moduleColor = staticAddressColor(pal);

    if (!process_) {
        painter.setPen(dim);
        painter.drawText(viewport()->rect().adjusted(12, 12, -12, -12), Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap,
                         tr("Attach to a game, then enter an address above (or use \"Browse memory\" in the "
                            "address list, scan results or Unreal tab)."));
        return;
    }
    for (int row = 0; row < rows(); ++row) {
        const mmod::Address rowAddress = top_ + static_cast<mmod::Address>(row * kBytesPerRow);
        const int y = row * lh;
        painter.setPen(modules_.find(rowAddress) ? moduleColor : dim);
        painter.drawText(4, y + ascent, formatAddress(rowAddress));
        for (int i = 0; i < kBytesPerRow; ++i) {
            const int index = row * kBytesPerRow + i;
            const mmod::Address at = rowAddress + static_cast<mmod::Address>(i);
            const bool ok = index < readable_.size() && readable_[index];
            const auto byte = ok ? static_cast<std::uint8_t>(data_[index]) : 0;
            const int hx = 4 + (kHexStart + i * 3) * cw;
            const int tx = 4 + (kTextStart + i) * cw;
            if (at == selected_) {
                painter.fillRect(QRect(hx - 2, y, cw * 2 + 4, lh), pal.highlight());
                painter.fillRect(QRect(tx, y, cw, lh), pal.highlight());
            }
            const bool recent = ok && index < changedAt_.size() && ms - changedAt_[index] < kHighlightMs;
            painter.setPen(at == selected_ ? pal.color(QPalette::HighlightedText)
                           : recent        ? changed
                           : ok            ? pal.color(QPalette::Text)
                                           : dim);
            painter.drawText(hx, y + ascent, ok ? QStringLiteral("%1").arg(byte, 2, 16, QLatin1Char('0')).toUpper()
                                                : QStringLiteral("??"));
            painter.drawText(tx, y + ascent, ok && byte >= 32 && byte < 127 ? QString(QChar(byte)) : QStringLiteral("."));
        }
    }
}

std::optional<mmod::Address> HexView::addressAt(const QPoint& position) const {
    const int row = position.y() / lineHeight();
    const int column = (position.x() - 4) / charWidth();
    int index = -1;
    if (column >= kHexStart && column < kHexStart + kBytesPerRow * 3) index = (column - kHexStart) / 3;
    if (column >= kTextStart && column < kTextStart + kBytesPerRow) index = column - kTextStart;
    if (index < 0 || row < 0 || row >= rows()) return std::nullopt;
    return top_ + static_cast<mmod::Address>(row * kBytesPerRow + index);
}

void HexView::mousePressEvent(QMouseEvent* event) {
    if (const auto at = addressAt(event->pos())) select(*at);
}

void HexView::mouseDoubleClickEvent(QMouseEvent* event) {
    if (const auto at = addressAt(event->pos())) editBytes(*at);
}

void HexView::keyPressEvent(QKeyEvent* event) {
    qint64 delta = 0;
    switch (event->key()) {
        case Qt::Key_Left: delta = -1; break;
        case Qt::Key_Right: delta = 1; break;
        case Qt::Key_Up: delta = -kBytesPerRow; break;
        case Qt::Key_Down: delta = kBytesPerRow; break;
        case Qt::Key_PageUp: verticalScrollBar()->setValue(verticalScrollBar()->value() - rows()); return;
        case Qt::Key_PageDown: verticalScrollBar()->setValue(verticalScrollBar()->value() + rows()); return;
        case Qt::Key_Return:
        case Qt::Key_Enter: editBytes(selected_); return;
        default: QAbstractScrollArea::keyPressEvent(event); return;
    }
    const mmod::Address next = selected_ + static_cast<mmod::Address>(delta);
    select(next);
    const mmod::Address bottom = top_ + static_cast<mmod::Address>(rows() * kBytesPerRow);
    if (next < top_) verticalScrollBar()->setValue(verticalScrollBar()->value() - 1);
    if (next >= bottom) verticalScrollBar()->setValue(verticalScrollBar()->value() + 1);
}

void HexView::editBytes(mmod::Address address) {
    if (!process_) return;
    std::uint8_t current[4] = {};
    const auto got = process_->read(address, current, sizeof(current));
    QString preset;
    for (std::size_t i = 0; i < got; ++i) preset += QStringLiteral("%1 ").arg(current[i], 2, 16, QLatin1Char('0')).toUpper();
    bool ok = false;
    const QString text = QInputDialog::getText(this, tr("Edit bytes"),
                                               tr("New bytes at %1 (hex, e.g. 90 90 or 0A 00 00 00):").arg(formatAddress(address)),
                                               QLineEdit::Normal, preset.trimmed(), &ok);
    if (!ok) return;
    try {
        const auto parsed = mmod::parse_value(mmod::ValueType::Bytes, text.toStdString());
        if (parsed.has_wildcards()) throw std::invalid_argument("Wildcards (??) can't be written.");
        // Writing through a const Process is fine: the handle has write access.
        if (!const_cast<mmod::Process*>(process_)->write(address, parsed.bytes.data(), parsed.bytes.size())) {
            throw std::invalid_argument("The write failed.");
        }
        emit logMessage(tr("Wrote %1 at %2.").arg(text.trimmed(), formatAddress(address)));
    } catch (const std::invalid_argument& e) {
        QMessageBox::warning(this, tr("Edit bytes"), QString::fromUtf8(e.what()));
    }
    refresh();
}

void HexView::contextMenuEvent(QContextMenuEvent* event) {
    if (const auto at = addressAt(event->pos())) select(*at);
    if (!process_) return;
    const mmod::Address at = selected_;
    QMenu menu(this);
    auto* add = menu.addMenu(tr("Add to address list as"));
    for (const auto& [type, label] : {std::pair{mmod::ValueType::Int32, tr("4 Bytes")}, std::pair{mmod::ValueType::Float, tr("Float")},
                                      std::pair{mmod::ValueType::Double, tr("Double")}, std::pair{mmod::ValueType::Int64, tr("8 Bytes")},
                                      std::pair{mmod::ValueType::Int16, tr("2 Bytes")}, std::pair{mmod::ValueType::Int8, tr("Byte")},
                                      std::pair{mmod::ValueType::Bool, tr("True/false")}}) {
        add->addAction(label, this, [this, at, type] { emit addRequested(at, type); });
    }
    menu.addAction(tr("Find out what writes to this address"), this, [this, at] { emit watchRequested(at, 4, mmod::WatchKind::Writes); });
    menu.addAction(tr("Find out what accesses this address"), this, [this, at] { emit watchRequested(at, 4, mmod::WatchKind::Accesses); });
    menu.addSeparator();
    menu.addAction(tr("Disassemble here"), this, [this, at] { emit disassembleRequested(at); });
    menu.addAction(tr("Dissect data here"), this, [this, at] { emit dissectRequested(at); });
    menu.addAction(tr("Edit bytes…"), this, [this, at] { editBytes(at); });
    menu.addAction(tr("Copy address"), this, [at] { QApplication::clipboard()->setText(formatAddress(at)); });
    menu.exec(event->globalPos());
}

}  // namespace mmod::app
