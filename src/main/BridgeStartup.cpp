#include "main/BridgeStartup.hpp"
#include "ui/Dialogs.hpp"

#include <QDialog>
#include <QElapsedTimer>
#include <QLabel>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QScrollBar>
#include <QTimer>
#include <QVBoxLayout>

namespace fencing {
namespace {
class StartupDialog final : public QDialog {
public:
    bool failed{};
    bool warn_on_exit{};
    void reject() override {
        // Do not enter another modal loop while the ready poll is active.
        if (!failed) return;
        if (!warn_on_exit || ui::confirmShutdown(this)) QDialog::reject();
    }
};
}

bool awaitBridge(adapters::LeRobotMotionAdapter& bridge, bool hardware_requested) {
    using Startup = adapters::LeRobotMotionAdapter::Startup;
    StartupDialog dialog;
    dialog.setWindowTitle("Fencing Robot");
    dialog.setWindowState(Qt::WindowMaximized);
    dialog.setStyleSheet(R"(
        QDialog, QLabel { background: #101217; color: #e8ebf0; font-size: 17px; }
        QLabel#headline { font-size: 27px; font-weight: bold; color: #f0c85a; }
        QPushButton { padding: 12px; color: #e8ebf0; background: #232832;
                      border: 1px solid #46505e; border-radius: 7px; font-size: 15px; }
        QPushButton:focus { border-color: #f0c85a; }
        QProgressBar { background: #232832; border: none; max-height: 8px; }
        QProgressBar::chunk { background: #f0c85a; }
        QPlainTextEdit { background: #171b22; color: #e8ebf0; }
    )");
    auto* layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(48, 20, 48, 20);
    layout->setSpacing(12);
    layout->addStretch();
    const auto label = [&](const QString& text) {
        auto* item = new QLabel(text);
        item->setTextFormat(Qt::PlainText);
        item->setAlignment(Qt::AlignCenter);
        item->setWordWrap(true);
        layout->addWidget(item);
        return item;
    };
    label("FENCING ROBOT");
    auto* title = label("Connecting to LeRobot");
    title->setObjectName("headline");
    auto* progress = new QProgressBar;
    progress->setRange(0, 0);
    progress->setTextVisible(false);
    layout->addWidget(progress);
    auto* stage = label("Starting Python environment");
    auto* error = label({});
    error->hide();
    auto* details = new QPushButton("Show diagnostics");
    details->setCheckable(true);
    layout->addWidget(details, 0, Qt::AlignCenter);
    auto* log = new QPlainTextEdit;
    log->setReadOnly(true);
    log->hide();
    layout->addWidget(log, 2);
    QObject::connect(details, &QPushButton::toggled, log, [=](bool show) {
        log->setVisible(show);
        details->setText(show ? "Hide diagnostics" : "Show diagnostics");
        log->verticalScrollBar()->setValue(log->verticalScrollBar()->maximum());
    });
    auto* ok = new QPushButton("OK");
    ok->setMinimumWidth(160);
    ok->hide();
    layout->addWidget(ok, 0, Qt::AlignCenter);
    layout->addStretch();
    QObject::connect(ok, &QPushButton::clicked, &dialog, &QDialog::reject);
    QElapsedTimer elapsed;
    elapsed.start();
    QTimer poll;
    QString previous_stage;
    QObject::connect(&poll, &QTimer::timeout, &dialog, [&] {
        const auto state = bridge.pollStartup();
        const auto current = QString::fromStdString(bridge.startupStage());
        const auto status = QString("%1   ·   %2 s").arg(current).arg(elapsed.elapsed() / 1000.0, 0, 'f', 1);
        if (current != previous_stage) {
            qInfo().noquote() << "LeRobot" << status;
            previous_stage = current;
        }
        stage->setText(status);
        if (state == Startup::Pending) return;
        poll.stop();
        if (state == Startup::Ready) {
            dialog.accept();
            return;
        }
        dialog.failed = true;
        dialog.warn_on_exit = hardware_requested && bridge.processRunning();
        const auto message = QString::fromStdString(bridge.lastError());
        qCritical().noquote() << status << message;
        title->setText("LeRobot startup failed");
        progress->hide();
        stage->setText("Last stage: " + status);
        error->setText(message.size() > 240 ? message.left(240) + "…" : message);
        error->show();
        ok->show();
        ok->setDefault(true);
        ok->setFocus();
    });
    QTimer diagnostics;
    QObject::connect(&diagnostics, &QTimer::timeout, log, [&] {
        if (!log->isVisible()) return;
        const QString text = QString::fromStdString(bridge.lastError() + "\n" + bridge.diagnostics());
        if (log->toPlainText() != text) {
            log->setPlainText(text);
            log->verticalScrollBar()->setValue(log->verticalScrollBar()->maximum());
        }
    });
    diagnostics.start(200);
    poll.start(50);
    return dialog.exec() == QDialog::Accepted;
}
} // namespace fencing
