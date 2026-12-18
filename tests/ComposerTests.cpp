#include "adapters/calibration/PlaceholderCalibrationAdapters.hpp"
#include "adapters/health/PlaceholderHealthAdapter.hpp"
#include "adapters/motion/SimulatedMotionAdapter.hpp"
#include "adapters/persistence/InMemoryRobotDataAdapter.hpp"
#include "adapters/power/PlaceholderPowerAdapter.hpp"
#include "adapters/safety/PlaceholderSafePowerAdapter.hpp"
#include "core/application/FencingRobotApplication.hpp"
#include "ui/MainWindow.hpp"

#include <QApplication>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QInputDialog>
#include <QMessageBox>
#include <chrono>
#include <QTimer>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <vector>

#define CHECK(expr) do { if (!(expr)) { \
    std::cerr << "FAIL: " << #expr << " at line " << __LINE__ << "\n"; \
    return EXIT_FAILURE; \
} } while(false)

namespace {
// Use the resize cursor to find the handles at the current timeline zoom.
std::vector<QPointF> motionHandles(QWidget& timeline) {
    std::vector<QPointF> handles;
    int left = -1;
    for (int x = 0; x < timeline.width(); ++x) {
        const QPointF point(x, 90);
        QMouseEvent hover(QEvent::MouseMove, point, timeline.mapToGlobal(point),
                          Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(&timeline, &hover);
        if (timeline.cursor().shape() == Qt::SizeHorCursor) {
            if (left < 0) left = x;
        } else if (left >= 0) {
            handles.emplace_back((left + x - 1) / 2.0, point.y());
            left = -1;
        }
    }
    return handles;
}

void drag(QWidget& widget, QPointF from, QPointF to) {
    const auto send = [&](QEvent::Type type, QPointF point, Qt::MouseButton button, Qt::MouseButtons buttons) {
        QMouseEvent event(type, point, widget.mapToGlobal(point), button, buttons, Qt::NoModifier);
        QApplication::sendEvent(&widget, &event);
    };
    send(QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
    send(QEvent::MouseMove, to, Qt::NoButton, Qt::LeftButton);
    send(QEvent::MouseButtonRelease, to, Qt::LeftButton, Qt::NoButton);
}
}

int main(int argc, char** argv) {
    using namespace fencing;
    QApplication qt(argc, argv);
    // Surface unexpected blocking dialogs as test failures with their actual message.
    QTimer modal_check;
    QObject::connect(&modal_check, &QTimer::timeout, [] {
        if (auto* message = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
            std::cerr << "Unexpected dialog: " << message->windowTitle().toStdString()
                      << " - " << message->text().toStdString() << std::endl;
            std::exit(EXIT_FAILURE);
        }
    });
    modal_check.start(100);

    using namespace std::chrono_literals;
    std::chrono::steady_clock::time_point host_time{}, playback_time{};
    adapters::SimulatedMotionAdapter motion([&] { return playback_time; });
    adapters::SimulatedCalibrationAdapter calibration;
    adapters::InMemoryRobotDataAdapter data;
    adapters::DemoPowerAdapter power;
    adapters::DemoHealthAdapter health;
    adapters::DemoSafePowerAdapter safe;
    // Keep timing scenarios independent of the installation's seven motion policies.
    CHECK(data.saveMovement({.id = "timing_fixture", .display_name = "Timing fixture",
                             .duration_seconds = 1.5, .minimum_duration_seconds = 0.75,
                             .maximum_duration_seconds = 3.0}));
    application::FencingRobotApplication app(motion, calibration, data, power, health, safe, [&] { return host_time; });
    ui::MainWindow window(app, app, app, app, "simulation");
    window.setRemoteStatus("http://127.0.0.1:8080");
    window.show();
    qt.processEvents();

    const auto buttons = window.findChildren<QPushButton*>();
    const auto button = [&](const QString& label) -> QPushButton* {
        for (auto* item : buttons)
            if (item->text().section('\n', 0, 0) == label) return item;
        return nullptr;
    };
    auto* start_button = button("Start selected drill");
    CHECK(std::ranges::any_of(window.findChildren<QLabel*>(), [](const QLabel* label) {
        return label->text().contains("http://127.0.0.1:8080");
    }));
    CHECK(start_button);
    CHECK(button("Reset") && !button("Restart"));
    QWidget* timeline = nullptr;
    for (auto* widget : window.findChildren<QWidget*>())
        if (widget->accessibleName() == "Drill timeline") timeline = widget;
    CHECK(timeline && button("New") && button("Timing fixture") && button("Forward") && button("Save drill"));
    for (const auto& movement : app.listMovements()) {
        const auto* card = button(QString::fromStdString(movement.display_name));
        CHECK(card && card->text().contains(QString("Min %1").arg(movement.minimum_duration_seconds)));
        CHECK(card->text().contains(QString("Default %1").arg(movement.duration_seconds)));
        CHECK(card->text().contains(QString("Max %1").arg(movement.maximum_duration_seconds)));
    }
    button("New")->click();
    button("Timing fixture")->click();
    button("Forward")->click();
    auto handles = motionHandles(*timeline);
    CHECK(handles.size() == 2);
    drag(*timeline, handles[1], handles[0]); // clamp right edge to the minimum
    button("Timing fixture")->click();
    // Numeric editing keeps its start fixed. The first block remains at its own duration.
    QTimer::singleShot(0, [] {
        if (auto* editor = qobject_cast<QInputDialog*>(QApplication::activeModalWidget())) {
            editor->setDoubleValue(1.8);
            editor->accept();
        }
    });
    handles = motionHandles(*timeline);
    CHECK(handles.size() == 4);
    const auto second_center = (handles[2] + handles[3]) / 2.0;
    const auto pixels_per_second = (handles[2].x() - handles[0].x()) / 0.75;
    QMouseEvent open(QEvent::MouseButtonDblClick, second_center, timeline->mapToGlobal(second_center),
                     Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(timeline, &open);
    drag(*timeline, handles[1], second_center); // stop at the same-lane neighbor
    drag(*timeline, handles[2], handles[2] + QPointF(0.25 * pixels_per_second, 0));
    button("Save drill")->click();
    const auto drills = app.listDrills();
    const auto saved = std::ranges::find(drills, std::string("Untitled drill"), &domain::Drill::name);
    CHECK(saved != drills.end() && saved->motion_steps.size() == 2);
    CHECK(std::abs(saved->motion_steps[0].duration_seconds - 0.75) < 1e-6);
    CHECK(std::abs(saved->motion_steps[1].start_time_seconds - 1.0) < 1e-6);
    CHECK(std::abs(saved->motion_steps[1].duration_seconds - 1.55) < 1e-6);
    CHECK(saved->positioning_steps.size() == 1);
    CHECK(saved->positioning_steps[0].start_time_seconds == 0 && saved->positioning_steps[0].duration_seconds == 2);
    button("Load")->click();
    handles = motionHandles(*timeline);
    CHECK(handles.size() == 4);
    drag(*timeline, handles[3], handles[3] + QPointF(4 * pixels_per_second, 0));
    CHECK(start_button->text() != "Start selected drill");
    CHECK(app.configureHandedness(domain::Handedness::Right) && app.calibrateRobot());
    CHECK(!app.startCurrentDrill());
    CHECK(app.checkRobotStatus().last_error.find("Save") != std::string::npos);
    start_button->click();
    CHECK(app.drillState() == domain::DrillState::Running);
    CHECK(data.findDrill(saved->id)->motion_steps[1].duration_seconds == 3.0);
    const auto advance = [&](auto host, auto playback) {
        host_time += host;
        playback_time += playback;
        app.tick();
        button("Refresh status")->click();
    };
    advance(1s, 700ms);
    CHECK(window.findChildren<QMessageBox*>().empty());
    advance(210ms, 150ms);
    CHECK(window.findChildren<QMessageBox*>().empty());
    advance(3s, 3s);
    CHECK(app.drillState() == domain::DrillState::Completed);
    const auto reports = window.findChildren<QMessageBox*>();
    CHECK(reports.size() == 1 && reports.front()->detailedText().contains("next step waited"));
    CHECK(reports.front()->detailedText().contains("backend measured 0.850 s"));
    button("Refresh status")->click();
    CHECK(window.findChildren<QMessageBox*>().size() == 1);
    button("Reset")->click();
    CHECK(app.drillState() == domain::DrillState::Resetting);
    advance(1s, 1s);
    advance(60s, 60s);
    CHECK(app.drillState() == domain::DrillState::Idle);
    CHECK(app.startCurrentDrill());
    CHECK(motion.startedMovements().back() == "timing_fixture");
    std::cout << "PASS: composer editing and persistence\n";
}
