#pragma once

#include <QAbstractScrollArea>
#include <QByteArray>
#include <QVector>

#include <optional>

#include <mmod/core/debugger.hpp>
#include <mmod/core/process.hpp>
#include <mmod/core/value.hpp>

class QTimer;

namespace mmod::app {

// A live hex view of the attached game's memory: 16 bytes per row with text, refreshed four times
// a second; bytes that just changed are highlighted. Only the rows on screen are read, so it's
// fast anywhere in a multi-gigabyte game.
class HexView final : public QAbstractScrollArea {
    Q_OBJECT

public:
    explicit HexView(QWidget* parent = nullptr);

    void setProcess(const mmod::Process* process, const mmod::ModuleMap& modules);
    void setModules(const mmod::ModuleMap& modules) { modules_ = modules; }
    void goTo(mmod::Address address);  // scrolls there and selects it
    mmod::Address topAddress() const { return top_; }
    mmod::Address selectedAddress() const { return selected_; }
    QByteArray visibleBytes() const { return data_; }  // what's on screen (for tests)
    void refresh();
    QSize minimumSizeHint() const override;  // wide enough for the address, hex and text columns
    QSize sizeHint() const override { return minimumSizeHint(); }

signals:
    void selectionChanged(mmod::Address address);
    void disassembleRequested(mmod::Address address);
    void dissectRequested(mmod::Address address);
    void watchRequested(mmod::Address address, int size, mmod::WatchKind kind);
    void addRequested(mmod::Address address, mmod::ValueType type);
    void logMessage(const QString& message);

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;

private:
    int rows() const;
    int lineHeight() const;
    int charWidth() const;
    std::optional<mmod::Address> addressAt(const QPoint& position) const;
    void scrolled(int value);
    void editBytes(mmod::Address address);
    void select(mmod::Address address);

    static constexpr int kRange = 1'000'000;  // rows the scroll bar covers either side of the anchor
    const mmod::Process* process_ = nullptr;
    mmod::ModuleMap modules_;
    mmod::Address anchor_ = 0;  // address at the middle of the scroll bar
    mmod::Address top_ = 0;     // first address on screen (multiple of 16)
    mmod::Address selected_ = 0;
    QByteArray data_;
    QVector<bool> readable_;
    QVector<qint64> changedAt_;  // per byte: when it last changed (ms), for highlighting
    QTimer* timer_ = nullptr;
};

}  // namespace mmod::app
