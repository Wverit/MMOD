#pragma once

#include <QDialog>
#include <QElapsedTimer>
#include <QPointer>
#include <QVector>

#include "address_list.hpp"

class QLabel;
class QPushButton;
class QTimer;

namespace mmod::app {

// The line chart in ValueGraphDialog: the last minute of a value.
class ValueGraphView final : public QWidget {
    Q_OBJECT

public:
    struct Sample {
        double seconds = 0;  // since the graph started
        double value = 0;
    };
    explicit ValueGraphView(QWidget* parent = nullptr);
    void setSamples(const QVector<Sample>* samples, double now) {
        samples_ = samples;
        now_ = now;
        update();
    }
    static constexpr double kWindowSeconds = 60;

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    const QVector<Sample>* samples_ = nullptr;
    double now_ = 0;
};

// Address list > right-click > Graph this value: reads the entry 10 times a second and draws the
// last minute, with the lowest, highest and current value. Handy for telling which of several
// candidates is really the one that moves with the game.
class ValueGraphDialog final : public QDialog {
    Q_OBJECT

public:
    ValueGraphDialog(AddressListModel* model, const AddressEntry& entry, QWidget* parent = nullptr);

    const QVector<ValueGraphView::Sample>& samples() const { return samples_; }

private:
    void sample();

    QPointer<AddressListModel> model_;
    AddressEntry entry_;
    QVector<ValueGraphView::Sample> samples_;
    QElapsedTimer clock_;
    bool paused_ = false;
    ValueGraphView* view_ = nullptr;
    QLabel* summary_ = nullptr;
    QPushButton* pause_ = nullptr;
    QTimer* timer_ = nullptr;
};

}  // namespace mmod::app
