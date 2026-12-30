#include "adapters/calibration/PlaceholderCalibrationAdapters.hpp"
#include "adapters/health/PlaceholderHealthAdapter.hpp"
#include "adapters/motion/SimulatedMotionAdapter.hpp"
#include "adapters/persistence/InMemoryRobotDataAdapter.hpp"
#include "adapters/power/PlaceholderPowerAdapter.hpp"
#include "adapters/safety/PlaceholderSafePowerAdapter.hpp"
#include "core/application/FencingRobotApplication.hpp"
#include "ui/MainWindow.hpp"

#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPushButton>
#include <QDialog>
#include <QPlainTextEdit>
#include <QMessageBox>
#include <QScrollArea>
#include <QScrollBar>
#include <QSlider>
#include <QStyleHints>
#include <QtTest/QTest>
#include <chrono>
#include <QTimer>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <utility>
#include <vector>

#define CHECK(expr) do { if (!(expr)) { \
    std::cerr << "FAIL: " << #expr << " at line " << __LINE__ << "\n"; \
    return EXIT_FAILURE; \
} } while(false)

namespace {
QPushButton* modalKey(const QString& text) {
    auto* dialog = QApplication::activeModalWidget();
    if (dialog) {
        for (auto* key : dialog->findChildren<QPushButton*>())
            if (key->text() == text) return key;
    }
    std::cerr << "Missing dialog key: " << text.toStdString() << std::endl;
    std::exit(EXIT_FAILURE);
}

void enterValue(const QString& value) {
    QTimer::singleShot(0, [=] {
        auto* dialog = QApplication::activeModalWidget();
        auto* field = dialog->findChild<QLineEdit*>();
        if (!field || field->testAttribute(Qt::WA_InputMethodEnabled) ||
            dialog->width() > 1024 || dialog->height() > 530) std::exit(EXIT_FAILURE);

        QTest::keyClicks(field, value);
        modalKey("Apply")->click();
    });
}

void answerDialog(const QString& title, QMessageBox::ButtonRole role, const QString& expected = {}) {
    QTimer::singleShot(0, [=] {
        auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (box && box->windowTitle() == title && box->text().contains(expected) &&
            box->defaultButton() == box->button(QMessageBox::Cancel)) {
            for (auto* button : box->buttons()) {
                if (box->buttonRole(button) == role) {
                    button->click();
                    return;
                }
            }
        }
        std::cerr << "Missing or unexpected dialog: " << title.toStdString() << "\n";
        std::exit(EXIT_FAILURE);
    });
}

// Use the resize cursor to find the handles at the current timeline zoom.
std::vector<QPointF> motionHandles(QWidget& timeline) {
    std::vector<QPointF> handles;
    int left = -1;
    for (int x = 0; x < timeline.width(); ++x) {
        const QPointF point(x, timeline.height() / 3);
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
    // Keep timing scenarios independent of the installation's motion policies.
    CHECK(data.saveMovement({.id = "timing_fixture", .display_name = "Timing fixture",
                             .duration_seconds = 1.5, .minimum_duration_seconds = 0.75,
                             .maximum_duration_seconds = 3.0}));
    application::FencingRobotApplication app(motion, calibration, data, power, health, safe, [&] { return host_time; });
    ui::MainWindow window(app, app, app, app, "simulation");
    window.setRemoteStatus("http://127.0.0.1:8080");
    window.resize(1024, 600);
    window.show();
    qt.processEvents();
    CHECK(window.size() == QSize(1024, 600));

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
    auto* reset = button("Reset robot");
    CHECK(reset && !button("Restart"));
    auto* pause_button = button("Pause");
    auto* resume = button("Resume");
    auto* cancel = button("Cancel");
    CHECK(pause_button && resume && cancel);
    CHECK(resume->x() < cancel->x() && cancel->x() < reset->x());
    CHECK(cancel->font() == resume->font() && cancel->font() == reset->font());
    const auto controls_disabled = [&] {
        return !pause_button->isEnabled() && !resume->isEnabled() && !cancel->isEnabled();
    };
    CHECK(controls_disabled());
    QWidget* timeline = nullptr;
    for (auto* widget : window.findChildren<QWidget*>())
        if (widget->accessibleName() == "Drill timeline") timeline = widget;
    CHECK(timeline && button("New") && button("Timing fixture") && button("Forward") && button("Save drill"));
    QComboBox* picker = nullptr;
    for (auto* combo : window.findChildren<QComboBox*>())
        if (combo->accessibleName() == "Saved drills") picker = combo;
    QLabel* name = nullptr;
    for (auto* edit : window.findChildren<QLabel*>())
        if (edit->accessibleName() == "Drill name") name = edit;
    auto* save = button("Save drill");
    auto* undo = button("Undo changes");
    auto* remove = button("Delete drill");
    CHECK(picker && name && undo && remove && !button("Load"));
    const auto edits = [&](bool modified) {
        return save->isEnabled() == modified && undo->isEnabled() == modified;
    };
    CHECK(edits(false) && remove->isEnabled() && name->text() == "Sample drill");
    CHECK(button("Rename") && window.findChildren<QLineEdit*>().empty());
    const auto rename = [&](QString text) {
        enterValue(text);
        button("Rename")->click();
    };
    QTimer::singleShot(0, [] {
        modalKey("Clear")->click();
        if (modalKey("Apply")->isEnabled()) std::exit(EXIT_FAILURE);
        modalKey("Shift")->click();
        modalKey("A")->click();
        modalKey("Cancel")->click();
    });
    button("Rename")->click();
    CHECK(edits(false) && name->text() == "Sample drill");
    rename("Changed");
    CHECK(edits(true) && !app.startCurrentDrill());
    CHECK(app.checkRobotStatus().last_error.find("Save") != std::string::npos);
    rename("Sample drill");
    CHECK(edits(false));
    rename("Unsaved");
    button("Timing fixture")->click();
    undo->click();
    CHECK(edits(false) && name->text() == "Sample drill" && motionHandles(*timeline).size() == 8);
    auto* zoom = window.findChild<QSlider*>();
    CHECK(zoom && zoom->accessibleName() == "Timeline zoom");
    auto* viewport = timeline->parentWidget();
    auto* scroll = qobject_cast<QScrollArea*>(viewport->parentWidget());
    CHECK(scroll && scroll->widget() == timeline);
    const auto fits = [&](const QWidget* widget) {
        return widget && widget->isVisible() &&
               window.rect().contains(QRect(widget->mapTo(&window, QPoint()), widget->size()));
    };
    const auto composer_fits = [&] {
        return fits(viewport) && timeline->height() == viewport->height() &&
               fits(zoom) && fits(start_button) && fits(reset) &&
               fits(pause_button) && fits(resume) && fits(cancel) && fits(button("EMERGENCY STOP")) &&
               fits(button("Backward")) && fits(save) && fits(undo) && fits(remove);
    };
    CHECK(composer_fits());
    auto* banner = window.findChild<QPushButton*>("drillNotice");
    CHECK(banner && !banner->isVisible());
    start_button->click();
    qt.processEvents();
    CHECK(!QApplication::activeModalWidget() && banner->isVisible() && banner->text().contains("calibration"));
    CHECK(fits(name) && fits(banner) && banner->width() >= banner->sizeHint().width());

    QTimer::singleShot(0, [] {
        auto* dialog = QApplication::activeModalWidget();
        if (!dialog->findChild<QPlainTextEdit*>()->toPlainText().contains("calibrated")) std::exit(EXIT_FAILURE);
        modalKey("OK")->click();
    });
    banner->click();
    CHECK(button("×"));
    button("×")->click();
    button("Refresh status")->click();
    CHECK(!banner->isVisible());
    CHECK(!app.startCurrentDrill());
    button("Refresh status")->click();
    CHECK(banner->isVisible());
    for (const auto& [page, action] : {std::pair{"REPOSITION", "Rotate base"},
                                       std::pair{"MONITOR", "Refresh status"},
                                       std::pair{"CONFIGURE", "Simulate calibration"}}) {
        CHECK(button(page));
        button(page)->click();
        qt.processEvents();
        CHECK(window.size() == QSize(1024, 600) && fits(button(action)) && fits(button("EMERGENCY STOP")));
        if (button(page) == button("REPOSITION")) {
            auto* distance = button("0.00 m");
            CHECK(distance);
            QTimer::singleShot(0, [] {
                for (const auto* key : {"0", ".", "3", "±", "Apply"}) modalKey(key)->click();
            });
            distance->click();
            CHECK(distance->text() == "-0.30 m");
        }
    }
    button("DRILLS")->click();
    qt.processEvents();
    const int compact_height = timeline->height();
    window.resize(1440, 900);
    qt.processEvents();
    CHECK(composer_fits() && timeline->height() > compact_height);
    window.resize(1024, 530);
    zoom->setValue(zoom->minimum());
    qt.processEvents();
    CHECK(window.size() == QSize(1024, 530) && composer_fits());
    CHECK(timeline->width() == viewport->width());
    window.resize(1024, 600);
    zoom->setValue(100);
    qt.processEvents();
    const int normal_width = timeline->width();
    auto* horizontal = scroll->horizontalScrollBar();
    horizontal->setValue(200);
    zoom->setValue(200);
    qt.processEvents();
    CHECK(horizontal->value() == 400 && timeline->width() > normal_width);
    CHECK(composer_fits() && start_button->text() == "Start selected drill");
    horizontal->setValue(0);
    zoom->setValue(120);
    qt.processEvents();
    auto* library = window.findChild<QScrollArea*>("motionLibrary");
    CHECK(library);
    for (const auto& movement : app.listMovements()) {
        auto* card = button(QString::fromStdString(movement.display_name));
        CHECK(card);
        library->ensureWidgetVisible(card, 0, 0);
        CHECK(card->visibleRegion().boundingRect() == card->rect());
        CHECK(fits(card) && card->text().section('\n', 1) == QString("%1 / %2 / %3")
            .arg(movement.minimum_duration_seconds).arg(movement.duration_seconds)
            .arg(movement.maximum_duration_seconds));
        CHECK(card->accessibleDescription().contains(QString("Min %1").arg(movement.minimum_duration_seconds)));
        CHECK(card->accessibleDescription().contains(QString("Default %1").arg(movement.duration_seconds)));
        CHECK(card->accessibleDescription().contains(QString("Max %1").arg(movement.maximum_duration_seconds)));
    }
    button("New")->click();
    CHECK(name->text() == "Unnamed drill" && !QApplication::activeModalWidget());
    auto* screen = QTest::createTouchDevice();
    auto* fixture = button("Timing fixture");
    QTest::touchEvent(fixture, screen).press(0, QPoint(20, 20), fixture);
    QTest::touchEvent(fixture, screen).release(0, QPoint(20, 20), fixture);
    CHECK(motionHandles(*timeline).size() == 2);
    undo->click();
    const auto place = [&](QPushButton* source, QPoint point) {
        auto drag = QTest::touchEvent(source, screen, false);
        qt.processEvents();
        drag.press(0, QPoint(20, source->height() / 2), source).commit();
        drag.move(0, point, timeline).commit();
        drag.release(0, point, timeline).commit();
    };
    place(fixture, QPoint(200, -20));
    CHECK(edits(false));
    place(fixture, QPoint(200, 60));
    const auto placed = motionHandles(*timeline);
    CHECK(placed.size() == 2 && std::abs(placed[0].x() - 200) < 15);
    place(fixture, QPoint(230, 60));
    CHECK(motionHandles(*timeline) == placed);
    undo->click();
    const auto speed_it = std::ranges::find_if(buttons, [](auto* b) { return b->accessibleName() == "Forward speed"; });
    CHECK(speed_it != buttons.end());
    auto* speed = *speed_it;
    QTimer::singleShot(0, [] {
        modalKey("Clear")->click();
        modalKey("2")->click();
        if (!modalKey("Apply")->isEnabled()) std::exit(EXIT_FAILURE);
        modalKey("Clear")->click();
        modalKey("3")->click();
        if (modalKey("Apply")->isEnabled()) std::exit(EXIT_FAILURE);

        modalKey("Backspace")->click();
        for (const auto* key : {"0", ".", "2", "5", "Apply"}) modalKey(key)->click();
    });
    speed->click();
    CHECK(speed->text() == "0.25 m/s");
    place(button("Forward"), QPoint(230, 120));
    CHECK(edits(true));
    undo->click();
    CHECK(edits(false) && !remove->isEnabled() && picker->currentIndex() == -1);
    button("Forward")->click();
    CHECK(edits(true));
    undo->click();
    CHECK(edits(false));
    button("Timing fixture")->click();
    CHECK(edits(true));
    button("Forward")->click();
    auto handles = motionHandles(*timeline);
    CHECK(handles.size() == 2);
    // Exercise Qt's touch-to-mouse delivery, including a pause mid-drag.
    auto* hints = QApplication::styleHints();
    const int normal_hold = hints->mousePressAndHoldInterval();
    hints->setMousePressAndHoldInterval(80);
    const QPoint center = ((handles[0] + handles[1]) / 2).toPoint();
    const QPoint moved = center + QPoint(30, 0);
    auto touch = QTest::touchEvent(timeline, screen, false);
    const QPoint tap = center - QPoint(120, 0);
    touch.press(0, tap, timeline).commit();
    touch.release(0, tap, timeline).commit();
    QTest::qWait(150);
    CHECK(!QApplication::activePopupWidget() && motionHandles(*timeline) == handles);
    touch.press(0, center, timeline).commit();
    touch.move(0, moved, timeline).commit();
    QTest::qWait(150);
    CHECK(!QApplication::activePopupWidget());
    touch.release(0, moved, timeline).commit();
    auto moved_handles = motionHandles(*timeline);
    CHECK(moved_handles.size() == 2 && moved_handles[0].x() == handles[0].x() + 30);
    const QPoint edge = moved_handles[1].toPoint();
    const QPoint shorter = edge - QPoint(30, 0);
    touch.press(0, edge, timeline).commit();
    touch.move(0, shorter, timeline).commit();
    QTest::qWait(150);
    CHECK(!QApplication::activePopupWidget());
    touch.release(0, shorter, timeline).commit();
    auto shorter_handles = motionHandles(*timeline);
    CHECK(shorter_handles.size() == 2 && shorter_handles[1].x() == moved_handles[1].x() - 30);

    const QPoint lower_lane(center.x(), timeline->height() * 3 / 4);
    for (const auto point : {moved, lower_lane}) {
        touch.press(0, point, timeline).commit();
        touch.move(0, point + QPoint(1, 1), timeline).commit();
        CHECK(QTest::qWaitFor([] { return QApplication::activePopupWidget() != nullptr; }, 1000));
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        CHECK(menu);
        touch.release(0, point, timeline).commit();
        CHECK(menu->isVisible());
        CHECK(menu->actions().first()->isVisible() == (point == moved));
        auto* remove_step = menu->actions().last();
        CHECK(remove_step->text() == "Remove step");
        const auto target = menu->actionGeometry(remove_step).center();
        QTest::touchEvent(menu, screen).press(0, target, menu);
        QTest::touchEvent(menu, screen).release(0, target, menu);
        CHECK(!menu->isVisible() && motionHandles(*timeline).empty());
    }
    CHECK(edits(false));
    hints->setMousePressAndHoldInterval(normal_hold);
    button("Timing fixture")->click();
    button("Forward")->click();
    QContextMenuEvent right_click(QContextMenuEvent::Mouse, center, timeline->mapToGlobal(center));
    QApplication::sendEvent(timeline, &right_click);
    CHECK(qobject_cast<QMenu*>(QApplication::activePopupWidget()));
    QApplication::activePopupWidget()->close();
    zoom->setValue(zoom->maximum());
    qt.processEvents();
    const auto enlarged = motionHandles(*timeline);
    CHECK(enlarged.size() == 2 && enlarged[1].x() > handles[1].x());
    zoom->setValue(120);
    qt.processEvents();
    CHECK(motionHandles(*timeline) == handles);
    drag(*timeline, handles[1], handles[0]); // clamp right edge to the minimum
    // The midpoint of the original 1.5 s block is now the first free time (0.75 s).
    const auto drop_point = (handles[0] + handles[1]) / 2.0;
    QMimeData payload;
    payload.setData("application/x-fencing-timeline-step", "motion|timing_fixture");
    QDragEnterEvent enter(drop_point.toPoint(), Qt::CopyAction, &payload, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(timeline, &enter);
    CHECK(enter.isAccepted());
    QDropEvent drop(drop_point, Qt::CopyAction, &payload, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(timeline, &drop);
    CHECK(drop.isAccepted());
    // Numeric editing keeps its start fixed. The first block remains at its own duration.
    enterValue("1.8");
    handles = motionHandles(*timeline);
    CHECK(handles.size() == 4);
    const auto second_center = (handles[2] + handles[3]) / 2.0;
    const auto pixels_per_second = (handles[2].x() - handles[0].x()) / 0.75;
    CHECK(std::abs(pixels_per_second - 300.0) < 1.0); // 120% of 250 px/s
    QMouseEvent open(QEvent::MouseButtonDblClick, second_center, timeline->mapToGlobal(second_center),
                     Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(timeline, &open);
    drag(*timeline, handles[1], second_center); // stop at the same-lane neighbor
    drag(*timeline, handles[2], handles[2] + QPointF(0.25 * pixels_per_second, 0));
    button("Save drill")->click();
    const auto drills = app.listDrills();
    const auto saved = std::ranges::find(drills, std::string("Unnamed drill"), &domain::Drill::name);
    CHECK(saved != drills.end() && saved->motion_steps.size() == 2);
    CHECK(std::abs(saved->motion_steps[0].duration_seconds - 0.75) < 1e-6);
    CHECK(std::abs(saved->motion_steps[1].start_time_seconds - 1.0) < 1e-6);
    CHECK(std::abs(saved->motion_steps[1].duration_seconds - 1.55) < 1e-6);
    CHECK(saved->positioning_steps.size() == 1);
    CHECK(saved->positioning_steps[0].speed_mps == 0.25);
    CHECK(saved->positioning_steps[0].start_time_seconds == 0 && saved->positioning_steps[0].duration_seconds == 2);
    const auto saved_id = QString::fromStdString(saved->id);
    CHECK(edits(false) && remove->isEnabled() && picker->currentData() == saved_id);
    picker->setCurrentIndex(picker->findData("sample"));
    CHECK(name->text() == "Sample drill" && motionHandles(*timeline).size() == 8);
    rename("Z renamed");
    answerDialog("Unsaved changes", QMessageBox::RejectRole);
    picker->setCurrentIndex(picker->findData(saved_id));
    CHECK(name->text() == "* Z renamed" && picker->currentData() == "sample" && edits(true));
    // Saving reorders the list. The original destination still loads.
    answerDialog("Unsaved changes", QMessageBox::AcceptRole);
    picker->setCurrentIndex(picker->findData(saved_id));
    CHECK(data.findDrill("sample")->name == "Z renamed");
    CHECK(name->text() == "Unnamed drill" && picker->currentData() == saved_id && edits(false));
    picker->setCurrentIndex(picker->findData("sample"));
    rename("Unsaved rename");
    answerDialog("Delete drill", QMessageBox::RejectRole, "Z renamed");
    remove->click();
    CHECK(name->text() == "* Unsaved rename" && data.findDrill("sample") && edits(true));
    answerDialog("Delete drill", QMessageBox::DestructiveRole, "Z renamed");
    remove->click();
    CHECK(!data.findDrill("sample") && data.findDrill(saved->id));
    CHECK(picker->count() == 1 && picker->currentIndex() == -1);
    CHECK(!remove->isEnabled() && edits(false) && motionHandles(*timeline).empty());
    CHECK(!app.startCurrentDrill() && app.checkRobotStatus().last_error.find("Select") != std::string::npos);
    rename("Discard this draft");
    answerDialog("Unsaved changes", QMessageBox::DestructiveRole);
    picker->setCurrentIndex(0);
    CHECK(name->text() == "Unnamed drill" && picker->currentData() == saved_id && edits(false));
    handles = motionHandles(*timeline);
    CHECK(handles.size() == 4);
    drag(*timeline, handles[3], handles[3] + QPointF(0.25 * pixels_per_second, 0));
    CHECK(edits(true));
    const auto resized = motionHandles(*timeline);
    CHECK(resized.size() == 4);
    drag(*timeline, resized[3], handles[3]);
    CHECK(edits(false));
    drag(*timeline, handles[3], handles[3] + QPointF(4 * pixels_per_second, 0));
    CHECK(start_button->text() != "Start selected drill");
    CHECK(app.configureHandedness(domain::Handedness::Right) && app.calibrateRobot());
    CHECK(!app.startCurrentDrill());
    CHECK(app.checkRobotStatus().last_error.find("Save") != std::string::npos);
    start_button->click();
    CHECK(app.drillState() == domain::DrillState::Running);
    CHECK(!banner->isVisible());
    CHECK(pause_button->isEnabled() && !resume->isEnabled() && cancel->isEnabled());
    pause_button->click();
    CHECK(app.drillState() == domain::DrillState::Paused);
    CHECK(!pause_button->isEnabled() && resume->isEnabled() && !cancel->isEnabled());
    resume->click();
    CHECK(app.drillState() == domain::DrillState::Running);
    CHECK(pause_button->isEnabled() && !resume->isEnabled() && cancel->isEnabled());
    cancel->click();
    CHECK(app.drillState() == domain::DrillState::Cancelled && controls_disabled());
    start_button->click();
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
    CHECK(controls_disabled());
    CHECK(!QApplication::activeModalWidget() && banner->isVisible() && banner->text().contains("Timing"));
    QTimer::singleShot(0, [] {
        const auto details = QApplication::activeModalWidget()->findChild<QPlainTextEdit*>()->toPlainText();
        if (!details.contains("next step waited") || !details.contains("backend measured 0.850 s"))
            std::exit(EXIT_FAILURE);
        modalKey("Mute for this session")->click();
    });
    banner->click();
    CHECK(!banner->isVisible());
    reset->click();
    CHECK(app.drillState() == domain::DrillState::Resetting);
    CHECK(controls_disabled());
    advance(1s, 1s);
    advance(60s, 60s);
    CHECK(app.drillState() == domain::DrillState::Idle);
    bool blocked_motion = false;
    QTimer::singleShot(0, [&] {
        auto* warning = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (!warning || !warning->defaultButton()) return;
        blocked_motion = !app.startCurrentDrill() && !app.resetDrill() &&
                         !app.requestManualAxialMovement(0.1) && !app.requestManualRotation(10);
        warning->defaultButton()->click();
    });
    CHECK(!window.close() && window.isVisible() && blocked_motion);
    CHECK(app.drillState() == domain::DrillState::Idle);
    CHECK(app.startCurrentDrill());
    CHECK(motion.startedMovements().back() == "timing_fixture");
    advance(1s, 700ms);
    advance(210ms, 200ms);
    advance(3s, 3s);
    CHECK(app.drillState() == domain::DrillState::Completed);
    CHECK(window.findChildren<QMessageBox*>().empty());
    CHECK(std::ranges::any_of(window.findChildren<QLabel*>(), [](const QLabel* label) {
        return label->text().contains("backend measured 0.900 s");
    }));
    {
        ui::MainWindow next_session(app, app, app, app, "simulation");
        CHECK(!banner->isVisible());
        CHECK(next_session.findChild<QPushButton*>("drillNotice")->text().contains("Timing"));
    }
    {
        struct Monitor : ports::driving::ForMonitoringRobot {
            domain::RobotStatus status;
            domain::RobotStatus checkRobotStatus() const override { return status; }
        } monitor;
        monitor.status.drill_state = domain::DrillState::Failed;
        monitor.status.last_drill_failure = domain::DrillFailure{1, 1,
            "Positioning step 2 (forward 0.3 m/s) failed: Positioning speed 0.3 m/s exceeds the drive limit"};
        monitor.status.run_number = 1;
        ui::MainWindow failed(app, app, app, monitor, "lerobot");
        auto* failure = failed.findChild<QPushButton*>("drillNotice");
        CHECK(failure->text().contains("Positioning step 2") && failure->text().contains("Lower the base speed"));
        monitor.status.last_drill_failure = domain::DrillFailure{2, 1,
            "Motion step 3 (cut_3) failed: arm did not reach its saved target"};
        failed.setRemoteStatus("connected");
        CHECK(failure->text().contains("Motion step 3") && failure->text().contains("Arm missed"));
    }
    QTimer::singleShot(0, [] {
        QTest::keyClick(QApplication::activeModalWidget(), Qt::Key_Escape);
    });
    CHECK(!window.close() && window.isVisible());
    QTimer::singleShot(0, [] {
        auto* warning = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (!warning || !warning->text().contains("de-torque") ||
            !warning->informativeText().contains("support the arm") ||
            warning->buttons().size() != 2 || !warning->defaultButton() ||
            warning->defaultButton()->text() != "Return" ||
            warning->escapeButton() != warning->defaultButton()) return;
        for (auto* action : warning->buttons()) {
            if (action->text() == "Close and De-torque") {
                action->click();
                return;
            }
        }
    });
    CHECK(window.close() && !window.isVisible());
    std::cout << "PASS: composer editing and persistence\n";
}
