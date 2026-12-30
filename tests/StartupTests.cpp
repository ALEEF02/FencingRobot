#include "main/BridgeStartup.hpp"

#include <QApplication>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTimer>
#include <chrono>
#include <iostream>

int main(int argc, char** argv) {
    using namespace std::chrono_literals;
    QApplication app(argc, argv);
    if (argc != 3) return 1;
    for (const std::string mode : {"staged", "early-exit", "timeout"}) {
        fencing::adapters::LeRobotProcessConfig config{
            .program = argv[1],
            .arguments = {argv[2], "--mode", mode},
            .startup_timeout = mode == "timeout" ? 900ms : 2500ms,
            .shutdown_timeout = 200ms
        };
        fencing::adapters::LeRobotMotionAdapter adapter(config);
        bool saw_stage = false;
        bool acknowledged = false;
        QTimer observer;
        QObject::connect(&observer, &QTimer::timeout, [&] {
            auto* dialog = QApplication::activeModalWidget();
            if (!dialog) return;
            QString text;
            for (auto* label : dialog->findChildren<QLabel*>())
                if (label->isVisible()) text += label->text();
            if (text.contains("Connecting") && text.contains("Loading LeRobot")) saw_stage = true;
            if (!text.contains("startup failed")) return;
            auto* log = dialog->findChild<QPlainTextEdit*>();
            for (auto* button : dialog->findChildren<QPushButton*>()) {
                if (button->text() == "Show diagnostics") button->click();
                if (button->text() != "OK" || !button->isVisible() || log->toPlainText().isEmpty()) continue;
                const QString expected = mode == "timeout" ? "did not report ready" : "Permission denied";
                acknowledged = text.contains(expected) && log->toPlainText().contains(expected);
                button->click();
            }
        });
        observer.start(20);
        const bool ready = fencing::awaitBridge(adapter, false);
        if (mode == "staged" ? (!ready || !saw_stage) : (ready || !acknowledged)) {
            std::cerr << "Unexpected loading screen behavior for " << mode << '\n';
            return 1;
        }
    }
}
