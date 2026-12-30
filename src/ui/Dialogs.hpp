#pragma once

#include <QPushButton>
#include <QString>
#include <optional>

namespace fencing::ui {

bool confirmShutdown(QWidget* parent);
std::optional<QString> editName(QWidget* parent, const QString& name);
std::optional<double> editNumber(QWidget* parent, const QString& title, const QString& units,
                                 double initial, double minimum, double maximum, int decimals);

class NumberButton final : public QPushButton {
public:
    NumberButton(const QString& title, const QString& units, double initial,
                 double minimum, double maximum, int decimals);
    double value() const { return value_; }
private:
    double value_;
};

} // namespace fencing::ui
