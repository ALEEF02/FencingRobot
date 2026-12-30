# Fencing Robot

Remote-controlled fencing dummy with preset & custom drills.

## Quick start on a Raspberry Pi 5 (64-bit Raspberry Pi OS)

```bash
sudo apt update
sudo apt install -y build-essential cmake ninja-build qt6-base-dev qt6-httpserver-dev qt6-websockets-dev libsqlite3-dev python3
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/fencing_robot_ui --backend=sim
```
Python is only required for the bridge tests and LeRobot backend.

If Qt is not installed, CMake skips the UI but still builds the core/tests:
```bash
cmake -S . -B build -DFENCING_BUILD_UI=OFF
cmake --build build
ctest --test-dir build --output-on-failure
```

### Remote control

The UI requires Qt 6.4 or newer. It hosts an unauthenticated [HTTP/JSON API](docs/REMOTE_API.md) on `10.42.0.1:8080` by default. Configure the hotspot in the operating system. Anyone who can reach that address can issue commands. The Robot monitor shows the listener address or bind error.

Pass `--remote-address=<IPv4>` and `--remote-port=<port>` to select a different local address and port, or `--disable-remote` to turn the server off. For a local simulation, run `./build/fencing_robot_ui --backend=sim --remote-address=127.0.0.1` and query `curl http://127.0.0.1:8080/api/v1/status`.

### Run the UI on a PI through SSH
```bash
export XDG_RUNTIME_DIR=/run/user/$(id -u)
export WAYLAND_DISPLAY=wayland-0
export QT_QPA_PLATFORM=wayland
export DBUS_SESSION_BUS_ADDRESS=unix:path=$XDG_RUNTIME_DIR/bus

./build/fencing_robot_ui --backend=sim
```

### Try the simulated UI

The composer fits a 1024×600 display. Use **Zoom** above the timeline to change the time scale of both lanes from 40% to 300%. Zoom leaves drill timings and the 0.05-second drag grid unchanged. Hover over a narrow block to see its full name, start time, and duration.

**New** creates an **Unnamed drill** immediately. Use **Rename** to edit its name with the built-in keyboard. **Apply** changes the draft and **Cancel** leaves it alone. Numeric fields open a keypad with a decimal point and a sign key for signed values. A physical keyboard works in both editors.

Tap a card to append it to its lane, or drag it to place it at a specific time. The preview shows the snapped start time and highlights the target lane. Green means the step fits. Red means the spot is unavailable. Release outside the timeline to cancel. Leave gaps for pauses in that lane.

Press and hold a timeline step or right-click it to open its menu. Lift your finger, then tap **Remove step** to delete it. Motion steps also offer **Edit duration**. To move or resize a step, start dragging immediately.

Selecting a saved drill loads it immediately. If you have unsaved changes, you can save them, discard them, or cancel the switch. **Undo changes** restores the saved name and both timeline lanes, or clears a new draft. **Delete drill** asks for confirmation and leaves the composer blank so you can choose the next drill explicitly.

1. Open **Configuration**, choose Left or Right, click **Apply handedness**.
2. Click **Simulate calibration** (a fake calibration; there is no hardware).
3. Open **Drills**, select a saved drill and click **Start**.
4. Click or drag a motion onto the upper lane. Each card shows its minimum, default, and maximum duration. Drag either edge or double-click a block to edit that occurrence. **Save and start selected drill** saves the edited version before starting simulation.
5. Add positioning on the lower lane. A positioning step can span multiple motions and keeps its start and duration when a motion changes.
6. Tap a red failure banner or an amber timing banner for details. Use **×** to dismiss the banner, or start another drill directly. **Mute for this session** suppresses timing banners until the application reopens. Failures remain visible. **Monitor** retains the latest failure and timing report. The report identifies each affected occurrence, its scheduled and dispatched start, requested duration, elapsed time measured by the backend when available, elapsed time observed by the app, and whether the next step waited. The provisional reporting tolerance is 100 ms of unpaused drill time. A backend failure still ends the run.

The default database is `fencing_robot.sqlite3` under Qt's per-user application-data directory. Pass `--database=/path/to/file.sqlite3` to choose an explicit location. The application adds any missing built-in movements on startup, including the nine parry-to-cut combinations. It seeds the sample drill only when creating the movement library.

## LeRobot backend

Install `uv` and prepare the local `lerobot-fencing` environment first. Copy `build/bridges/lerobot_bridge.example.json` to a writable location, then update:
- robot.arm.id
- both arm serial paths
- RoboClaw serial path
- left_motor, m1_sign, and m2_sign if non-default
- counts_per_metre
- drive.max_speed
- all movement aliases

The loading screen shows the bridge stage and elapsed time. Allow up to 15 seconds for the bridge to report ready. If it fails, use **Show diagnostics** to view the recent bridge log, then press **OK** to exit. If hardware may still be connected, support the arm and confirm shutdown. When hardware was requested, missing calibration or a dry-run response fails startup.

### Start in dry-run mode
Dry-run is the default: it loads the real LeRobot configuration and saved motions, validates commands and timing, but does not connect to hardware.

```bash
./build/fencing_robot_ui \
  --backend=lerobot \
  --lerobot-root=/path/to/lerobot-fencing \
  --lerobot-config=/path/to/lerobot_bridge.json
```

### Run with hardware
Calibrate the arm separately with the LeRobot tooling before enabling hardware. The bridge never starts an interactive calibration; it checks that calibration already exists and connects with `calibrate=False`. Only after dry-run validation, add the explicit hardware flag:

```bash
./build/fencing_robot_ui \
  --backend=lerobot \
  --lerobot-root=/path/to/lerobot-fencing \
  --lerobot-config=/path/to/lerobot_bridge.json \
  --enable-hardware
```

```bash
export LEROBOT_ROOT="$HOME/lerobot-fencing"
export FENCING_ROOT="$HOME/FencingRobot"
export ROBOT_DATABASE="$HOME/.local/share/fencing-robot/fencing_robot.sqlite3"
export BRIDGE_CONFIG="$HOME/.config/fencing-robot/lerobot_bridge.json"
"$FENCING_ROOT/build/fencing_robot_ui" \
  --backend=lerobot \
  --database="$ROBOT_DATABASE" \
  --lerobot-root="$LEROBOT_ROOT" \
  --lerobot-config="$BRIDGE_CONFIG" \
  --bridge-script="$FENCING_ROOT/build/bridges/lerobot_bridge.py"
```
add `--enable-hardware` when ready.

This will
- Open the RoboClaw and stop the wheels.
- Connect both arm buses with calibrate=False.
- Read the current arm position.
- Set that position as the initial goal.
- Enable arm torque.

Use `--bridge-script=/path/to/lerobot_bridge.py` only when overriding the copy beside the executable. Manual axial movement is supported; manual rotation deliberately returns `false` until the chassis geometry is known. See [the implemented protocol](docs/MOTION_BRIDGE_PROTOCOL.md) for bridge messages and failure behavior.

## Structure

```text
src/
  core/                           # no Qt, LeRobot, ROS 2, or SQL headers
    domain/Types.hpp              # domain-only types, units
    ports/driving/                # 5 provided interfaces
    ports/driven/                 # 6 required interfaces
    application/                  # orchestration and business rules
  adapters/                       # technology-specific / fake implementations
    motion/                       # simulated, LeRobot process, ROS 2 placeholder
    persistence/                  # SQLite plus in-memory test adapter
    calibration/, power/, health/, safety/
  ui/MainWindow.*                 # Qt Widgets driving adapter
  main/main.cpp                   # composition root: chooses adapter
bridges/                           # LeRobot Python bridge and example config

docs/
  architecture.puml               # updated PlantUML with split maintenance ports
  ARCHITECTURE.md                 # ports, runtime boundaries, IPC
  REQUIREMENTS_TRACEABILITY.md    # how requirements map to starter components
  LEARNING_PATH.md                # suggested implementation sequence
  MOTION_BRIDGE_PROTOCOL.md       # implemented LeRobot IPC contract
tests/                             # core, SQLite, adapter, and bridge tests
```

## Main design decisions

- **Language:** C++20 in the domain, ports, Qt UI, and adapters. LeRobot remains a separate **Python** child process.
- **Qt style:** Qt Widgets for a compact onboard touchscreen. No QML needed for this starter.
- **Process boundary:** UI and core are in one C++ process. The LeRobot adapter owns a long-running Python child and communicates over newline-delimited JSON on standard input/output.
- **Swap point:** `ForExecutingRobotMotion` is domain-owned. The composition root chooses `SimulatedMotionAdapter`, `LeRobotMotionAdapter`, or `ROS2MotionAdapter`.
- **No fake safety assurance:** emergency stop, power model, torque/contact limits, mechanical handedness sensing, charge management, and driver watchdogs are **not implemented**.

## TODO
- [ ] The health, power, and software safe-power adapters still report simulated values, and `10 joules/step` is an intentionally meaningless demo placeholder.
- [ ] The project requirements currently specify an emergency-stop sequence that moves to en garde, lowers the blade, and shuts down. Whether moving the blade during an emergency is safe **must be resolved** by an appropriate safety analysis. A safety-rated, independently effective stop/torque-disable mechanism must not depend on Qt, Python, the Linux scheduler, or this application. A normal controlled cancellation/recovery is a distinct use case and is only marked TODO here.
- [ ] The LeRobot integration has automated fake-device and dry bridge tests, but no automated test enables hardware. Validate wheel polarity, encoder scaling, joint limits, saved movements, timeout behavior, and physical stopping independently before any live use.
- [ ] The GUI calibration action does not calibrate LeRobot hardware.
- [ ] The bridge checks for a calibration file but does not interactively verify calibration against the motors during startup.
- [ ] The software emergency stop is not safety-rated.
- [ ] Manual rotation is unavailable.
- [ ] There is no automatic bridge reconnection.
- [ ] There is no collision avoidance, chassis odometry, contact-force limiting, or independently verified stopping system.
- [ ] A SIGKILL, USB disconnect, or Linux failure can bypass orderly cleanup; the RoboClaw serial timeout and physical power stop remain necessary.
- [ ] When closing, we must safely dampen the joints instead of simply releasing control (Likely a new method in ForExecutingRobotMotion or ForEnteringSafePowerState)
