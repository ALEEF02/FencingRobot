#include "ui/Dialogs.hpp"

#include <QDialog>
#include <QGuiApplication>
#include <QInputMethod>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QRegularExpressionValidator>
#include <QVBoxLayout>
#include <vector>
#include <cmath>

namespace fencing::ui {

bool confirmShutdown(QWidget* parent) {
    QMessageBox warning(QMessageBox::Warning, "Close Fencing Robot",
        "Closing the application will de-torque the arm motors. The arm may drop.",
        QMessageBox::NoButton, parent);
    warning.setInformativeText(
        "This dialog does not stop motion. Wait until the robot is still, then hold and support the arm before closing.");
    auto* back = warning.addButton("Return", QMessageBox::RejectRole);
    auto* close = warning.addButton("Close and De-torque", QMessageBox::DestructiveRole);
    warning.setDefaultButton(back);
    warning.setEscapeButton(back);
    warning.exec();
    return warning.clickedButton() == close;
}

namespace {

class TouchEditor final : public QDialog {
public:
    TouchEditor(QWidget* parent, const QString& title, const QString& initial)
        : QDialog(parent), layout_(this) {
        setWindowTitle(title);
        setStyleSheet(R"(
            QDialog { background: #171B22; }
            QLabel { background: transparent; }
            QLineEdit { font-size: 20px; }
            QPushButton { min-height: 32px; padding: 5px 10px; font-size: 16px; }
        )");
        layout_.setSpacing(6);
        auto* heading = new QLabel(title);
        heading->setObjectName("pageTitle");
        layout_.addWidget(heading);
        input_.setText(initial);
        input_.setAccessibleName(title);
        input_.setAttribute(Qt::WA_InputMethodEnabled, false);
        layout_.addWidget(&input_);
        layout_.addWidget(&hint_);
        layout_.addLayout(&keys_);
        auto* actions = new QHBoxLayout;
        auto* cancel = new QPushButton("Cancel");
        apply_.setProperty("role", "primary");
        apply_.setDefault(true);
        actions->addWidget(cancel);
        actions->addWidget(&apply_);
        layout_.addLayout(actions);
        connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
        connect(&apply_, &QPushButton::clicked, this, &QDialog::accept);
    }

    QHBoxLayout* row() {
        auto* line = new QHBoxLayout;
        line->setSpacing(5);
        keys_.addLayout(line);
        return line;
    }

    QPushButton* key(QHBoxLayout* line, const QString& label) {
        auto* button = new QPushButton(label);
        button->setAutoDefault(false);
        button->setFocusPolicy(Qt::NoFocus);
        button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        line->addWidget(button);
        return button;
    }

    QPushButton* character(QHBoxLayout* line, QChar letter) {
        auto* button = key(line, letter);
        connect(button, &QPushButton::clicked, this, [this, button] { input_.insert(button->text()); });
        return button;
    }

    void nameKeyboard() {
        setMinimumWidth(710);
        std::vector<QPushButton*> letters;
        for (QString text : {"1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm"}) {
            auto* line = row();
            for (auto letter : text) {
                auto* button = character(line, letter);
                if (letter.isLetter()) letters.push_back(button);
            }
        }
        auto* tools = row();
        auto* shift = key(tools, "Shift");
        auto* symbols = key(tools, "Symbols");
        shift->setCheckable(true);
        symbols->setCheckable(true);
        const auto refresh = [letters, shift, symbols] {
            QString chars = symbols->isChecked() ? ".,:;!?-_+/()[]{}@#$%*='\"<>" : "qwertyuiopasdfghjklzxcvbnm";
            if (shift->isChecked()) chars = chars.toUpper();
            for (int i = 0; i < int(letters.size()); ++i) letters[i]->setText(chars.at(i));
            symbols->setText(symbols->isChecked() ? "ABC" : "Symbols");
        };
        connect(shift, &QPushButton::clicked, this, refresh);
        connect(symbols, &QPushButton::clicked, this, refresh);
        connect(key(tools, "Space"), &QPushButton::clicked, this, [this] { input_.insert(" "); });
        editingKeys(tools);
        const auto validate = [this] {
            const bool valid = !input_.text().trimmed().isEmpty();
            hint_.setText(valid ? "Apply to the draft, then save the drill." : "Enter a drill name.");
            apply_.setEnabled(valid);
        };
        connect(&input_, &QLineEdit::textChanged, this, validate);
        validate();
    }

    void numberPad(const QString& units, double minimum, double maximum, int decimals) {
        setMinimumWidth(370);
        const QString pattern = QString("%1[0-9]*(?:\\.[0-9]{0,%2})?")
                                    .arg(minimum < 0 ? "-?" : "").arg(decimals);
        input_.setValidator(new QRegularExpressionValidator(QRegularExpression(pattern), &input_));
        for (QString text : {"123", "456", "789"}) {
            auto* line = row();
            for (auto digit : text) character(line, digit);
        }
        auto* last = row();
        character(last, '.');
        character(last, '0');
        if (minimum < 0) {
            connect(key(last, "±"), &QPushButton::clicked, this, [this] {
                auto text = input_.text();
                input_.setText(text.startsWith('-') ? text.mid(1) : "-" + text);
            });
        }
        editingKeys(row());
        const auto validate = [=, this] {
            bool parsed = false;
            const auto value = input_.text().toDouble(&parsed);
            const bool valid = parsed && input_.hasAcceptableInput() && std::isfinite(value) &&
                               value >= minimum && value <= maximum;
            hint_.setText(QString("%1%2 – %3 %4").arg(valid ? "Range  " : "Enter a value in range  ")
                              .arg(minimum).arg(maximum).arg(units));
            apply_.setEnabled(valid);
        };
        connect(&input_, &QLineEdit::textChanged, this, validate);
        validate();
    }

    std::optional<QString> read() {
        QGuiApplication::inputMethod()->hide();
        input_.setFocus();
        input_.selectAll();
        if (exec() != Accepted) return std::nullopt;
        return input_.text().trimmed();
    }

private:
    void editingKeys(QHBoxLayout* line) {
        connect(key(line, "Clear"), &QPushButton::clicked, &input_, &QLineEdit::clear);
        auto* back = key(line, "Backspace");
        back->setAutoRepeat(true);
        connect(back, &QPushButton::clicked, &input_, &QLineEdit::backspace);
    }

    QVBoxLayout layout_;
    QVBoxLayout keys_;
    QLineEdit input_;
    QLabel hint_;
    QPushButton apply_{"Apply"};
};

} // namespace

std::optional<QString> editName(QWidget* parent, const QString& name) {
    TouchEditor editor(parent, "Rename drill", name);
    editor.nameKeyboard();
    return editor.read();
}

std::optional<double> editNumber(QWidget* parent, const QString& title, const QString& units,
                                 double initial, double minimum, double maximum, int decimals) {
    TouchEditor editor(parent, title + " (" + units + ")", QString::number(initial, 'f', decimals));
    editor.numberPad(units, minimum, maximum, decimals);
    if (auto text = editor.read()) return text->toDouble();
    return std::nullopt;
}

NumberButton::NumberButton(const QString& title, const QString& units, double initial,
                           double minimum, double maximum, int decimals) : value_(initial) {
    setAccessibleName(title);
    setMinimumHeight(42);
    const auto display = [=, this] {
        setText(QString::number(value_, 'f', decimals) + " " + units);
    };
    display();
    connect(this, &QPushButton::clicked, this, [=, this] {
        if (auto value = editNumber(this, title, units, value_, minimum, maximum, decimals)) {
            value_ = *value;
            display();
        }
    });
}

} // namespace fencing::ui
