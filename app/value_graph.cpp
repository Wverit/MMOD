#include "value_graph.hpp"

#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

#include <mmod/core/value.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

namespace mmod::app {
namespace {

QString number(double v) {
    if (std::abs(v - std::round(v)) < 1e-9 && std::abs(v) < 1e15) return QString::number(static_cast<qint64>(std::round(v)));
    return QString::number(v, 'g', 7);
}

}  // namespace

ValueGraphView::ValueGraphView(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("valueGraphView"));
    setMinimumSize(320, 160);
}

void ValueGraphView::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QPalette pal = palette();
    p.fillRect(rect(), pal.base());
    const QFontMetrics fm = fontMetrics();
    const int left = fm.horizontalAdvance(QStringLiteral("-000000000")) + 8;
    const QRect plot = rect().adjusted(left, 10, -10, -fm.height() - 8);

    QColor grid = pal.text().color();
    grid.setAlphaF(0.15);
    QColor muted = pal.text().color();
    muted.setAlphaF(0.65);
    p.setPen(grid);
    p.drawRect(plot);

    // Time axis: the last minute, "now" on the right.
    p.setPen(muted);
    for (int s = 0; s <= 60; s += 15) {
        const int x = plot.right() - static_cast<int>(plot.width() * s / kWindowSeconds);
        p.setPen(grid);
        p.drawLine(x, plot.top(), x, plot.bottom());
        p.setPen(muted);
        const QString label = s == 0 ? tr("now") : tr("-%1 s").arg(s);
        p.drawText(QRect(x - 40, plot.bottom() + 4, 80, fm.height()), Qt::AlignHCenter, label);
    }
    if (!samples_ || samples_->isEmpty()) {
        p.drawText(plot, Qt::AlignCenter, tr("No readings yet"));
        return;
    }

    // Value axis: the range of what's on screen, with a little room.
    double lo = std::numeric_limits<double>::max();
    double hi = std::numeric_limits<double>::lowest();
    for (const auto& s : *samples_) {
        if (now_ - s.seconds > kWindowSeconds) continue;
        lo = std::min(lo, s.value);
        hi = std::max(hi, s.value);
    }
    if (lo > hi) return;
    if (hi - lo < 1e-9) {
        lo -= 1;
        hi += 1;
    }
    const double pad = (hi - lo) * 0.08;
    lo -= pad;
    hi += pad;
    for (int i = 0; i <= 4; ++i) {
        const double v = lo + (hi - lo) * i / 4;
        const int y = plot.bottom() - static_cast<int>(plot.height() * i / 4.0);
        p.setPen(grid);
        p.drawLine(plot.left(), y, plot.right(), y);
        p.setPen(muted);
        p.drawText(QRect(0, y - fm.height() / 2, left - 6, fm.height()), Qt::AlignRight | Qt::AlignVCenter, number(v));
    }

    auto point = [&](const ValueGraphView::Sample& s) {
        const double x = plot.right() - plot.width() * (now_ - s.seconds) / kWindowSeconds;
        const double y = plot.bottom() - plot.height() * (s.value - lo) / (hi - lo);
        return QPointF(x, y);
    };
    QPainterPath path;
    bool started = false;
    for (const auto& s : *samples_) {
        if (now_ - s.seconds > kWindowSeconds) continue;
        // A step line: the value holds until it changes, like it does in the game.
        const QPointF at = point(s);
        if (!started) {
            path.moveTo(at);
            started = true;
        } else {
            path.lineTo(at.x(), path.currentPosition().y());
            path.lineTo(at);
        }
    }
    p.setClipRect(plot.adjusted(0, -2, 0, 2));
    p.setPen(QPen(pal.highlight().color(), 2));
    p.drawPath(path);
    p.setBrush(pal.highlight());
    p.drawEllipse(point(samples_->back()), 3, 3);
}

ValueGraphDialog::ValueGraphDialog(AddressListModel* model, const AddressEntry& entry, QWidget* parent)
    : QDialog(parent), model_(model), entry_(entry) {
    setObjectName(QStringLiteral("valueGraphDialog"));
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowTitle(tr("Graph: %1").arg(entry.description.isEmpty() ? addressText(entry) : entry.description));
    auto* layout = new QVBoxLayout(this);
    view_ = new ValueGraphView;
    layout->addWidget(view_, 1);
    auto* row = new QHBoxLayout;
    summary_ = new QLabel;
    summary_->setObjectName(QStringLiteral("valueGraphSummary"));
    row->addWidget(summary_, 1);
    pause_ = new QPushButton(tr("Pause"));
    pause_->setObjectName(QStringLiteral("valueGraphPause"));
    pause_->setCheckable(true);
    connect(pause_, &QPushButton::toggled, this, [this](bool on) {
        paused_ = on;
        pause_->setText(on ? tr("Resume") : tr("Pause"));
    });
    auto* clear = new QPushButton(tr("Clear"));
    connect(clear, &QPushButton::clicked, this, [this] {
        samples_.clear();
        sample();
    });
    row->addWidget(pause_);
    row->addWidget(clear);
    layout->addLayout(row);
    resize(640, 360);

    clock_.start();
    timer_ = new QTimer(this);
    connect(timer_, &QTimer::timeout, this, &ValueGraphDialog::sample);
    timer_->start(100);
    sample();
}

void ValueGraphDialog::sample() {
    const double now = clock_.elapsed() / 1000.0;
    if (!paused_) {
        std::optional<double> value;
        mmod::Process* process = model_ ? model_->process() : nullptr;
        if (process) {
            if (const auto at = model_->resolve(entry_)) {
                std::vector<std::byte> bytes(static_cast<std::size_t>(entry_.length));
                if (process->read(*at, bytes.data(), bytes.size()) == bytes.size()) {
                    if (entry_.type == mmod::ValueType::Bool) {
                        value = bytes.at(0) != std::byte{0} ? 1.0 : 0.0;  // true is drawn as 1, false as 0
                    } else {
                        bool ok = false;
                        const double v = QString::fromStdString(mmod::format_value(entry_.type, bytes)).toDouble(&ok);
                        if (ok && std::isfinite(v)) value = v;
                    }
                }
            }
        }
        if (value) {
            samples_.append({now, *value});
            // Keep a little more than what's drawn.
            while (!samples_.isEmpty() && now - samples_.front().seconds > ValueGraphView::kWindowSeconds + 5) {
                samples_.removeFirst();
            }
        }
        if (!process) {
            summary_->setText(tr("Not attached to the game."));
        } else if (!value) {
            summary_->setText(tr("Can't read the value right now."));
        } else {
            double lo = value.value();
            double hi = lo;
            for (const auto& s : samples_) {
                if (now - s.seconds > ValueGraphView::kWindowSeconds) continue;
                lo = std::min(lo, s.value);
                hi = std::max(hi, s.value);
            }
            summary_->setText(tr("Now: %1    Lowest: %2    Highest: %3    (last minute)")
                                  .arg(number(*value), number(lo), number(hi)));
        }
        view_->setSamples(&samples_, now);
    }
}

}  // namespace mmod::app
