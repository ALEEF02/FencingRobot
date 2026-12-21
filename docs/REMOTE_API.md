# Remote control HTTP API

The onboard application runs a JSON API on the same Qt event loop as the UI. Configure the Pi's hotspot separately and connect the second device to it. Check **Robot monitor → Remote API** for the listening URL. Use that numeric address for requests. There is no sign-in or browser page. Anyone with network access to the listener can control the current drill and request movement.

| Startup option | Default | Behavior |
|---|---|---|
| `--disable-remote` | Server enabled | Starts the onboard UI without opening a listener |
| `--remote-address=<IPv4>` | `10.42.0.1` | Binds to one local IPv4 address. Use `127.0.0.1` for local tests. |
| `--remote-port=<port>` | `8080` | Accepts ports 1 through 65535 |

An unavailable address or busy port leaves the UI operational. The application logs changes, checks the address every five seconds, closes the server on address loss and retries on the configured address. Restrict access to the hotspot network using the host's routing and firewall configuration. The server validates the HTTP Host and rejects requests with a foreign Origin.

## Requests

Read status with GET. Send POST commands with `Content-Type: application/json`, a JSON object of at most 1024 bytes and no query parameters. Use `{}` for commands without arguments.

| Method and path | Behavior |
|---|---|
| `GET /api/v1/status` | Read current application state |
| `POST /api/v1/drill/start` | Start the saved drill selected on the onboard UI |
| `POST /api/v1/drill/pause` | Pause a running drill |
| `POST /api/v1/drill/resume` | Resume a paused drill |
| `POST /api/v1/drill/reset` | Stop playback, return to En Garde, then restore the starting distance when applicable |
| `POST /api/v1/manual/axial` | Send one signed distance in metres, e.g. `{"distance_m":-0.15}` |
| `POST /api/v1/emergency-stop` | Latch the software stop, cancel pending playback and request backend cancellation and safe power |

Select a saved drill on board and save any edits before remote Start. The remote supplies no drill ID. Start requires an idle robot and passes through the onboard readiness checks. A missing selection, unsaved edits, an active drill (including `Starting` or `Paused`), manual movement, reset, or an emergency-stop latch blocks Start. The run number advances when playback begins.

While the onboard shutdown confirmation is open, Start, Resume, Reset and manual movement requests return HTTP 409. Status, Pause and emergency stop remain available. Opening the dialog leaves existing motion in progress. Choosing **Return** restores normal command handling.

Reset replaces Restart. It cancels pending and active steps, moves the arm to the configured En Garde pose, then returns the base to the most recent run's starting position. Reset also works after completion or cancellation. A manual adjustment after a run invalidates its base return. With no valid origin, Reset only restores En Garde. A new run captures a fresh origin. The origin lasts for this application session.

Poll status after a reset. `Resetting` covers both recovery phases, `Idle` means success, and `Failed` includes the reason in `last_error`. Onboard Cancel can interrupt recovery. A reset never starts playback or clears an emergency stop. Send a separate Start to run the selection again. The previous `/api/v1/drill/restart` route returns 404.

Axial adjustments require `Idle`, `Completed`, `Cancelled` or `Failed` with no manual move active. Positive distances move forward and negative distances move backward. The permitted magnitude is greater than zero and at most one metre. The backend controls speed. Poll status for `manual_state` → `Idle`, `Running`, `Succeeded` or `Failed`. A running manual move blocks other moves and drill starts. Each POST is a separate command. Check status before retrying after a connection failure.

The software stop sets `EmergencyStopped` and prevents further movement requests. The safe-power adapter is a demonstration placeholder. An HTTP response confirms the software latch only. Physical stopping, power isolation and reset behavior require separate validation.

## Examples

For a local test, launch the simulator with `--remote-address=127.0.0.1`. Use the onboard controls to configure handedness, simulate calibration and select a saved drill.

```sh
api=http://127.0.0.1:8080/api/v1
curl "$api/status"
curl -H 'Content-Type: application/json' -d '{}' "$api/drill/start"
curl -H 'Content-Type: application/json' -d '{}' "$api/drill/pause"
curl -H 'Content-Type: application/json' -d '{}' "$api/drill/resume"
curl -H 'Content-Type: application/json' -d '{}' "$api/drill/reset"
```

Between drills, send an adjustment and poll for its outcome.

```sh
curl -H 'Content-Type: application/json' -d '{"distance_m":0.15}' "$api/manual/axial"
curl "$api/status"
```

Example status during an adjustment after the first drill completes. The current health adapter supplies a simulated health value.

```json
{"drill_state":"Completed","manual_state":"Running","run_number":1,"calibrated":true,"handedness":"Right","healthy":true,"last_error":""}
```

## Responses

A successful command returns `accepted`, `drill_state`, `manual_state` and `run_number`. An acceptance describes the application's decision. The bridge can subsequently report failure. Read status for the latest state and error.

| Code | Meaning |
|---|---|
| 200 | Status or command accepted by the application |
| 202 | Preflight, reset or manual execution pending |
| 400 | Invalid payload, content type or distance |
| 403 | Host or Origin mismatch |
| 404 | Unknown route |
| 405 | Wrong method |
| 409 | Application state prevents the operation |
| 503 | Backend unavailable or rejected dispatch |

Example rejection during a paused drill

```json
{"accepted":false,"error":"invalid_state","message":"Manual base control requires idle state","drill_state":"Paused","manual_state":"Idle","run_number":1}
```

## Raspberry Pi acceptance checks

1. Verify the configured hotspot address and listener in Robot monitor. Connect the second device, move six metres from the base and verify that status matches the onboard display.
2. Under the project's hardware test procedure, measure the interval from issuing each command to the first observable corresponding robot behavior. Use a common time reference such as a video showing the controller and robot. Record HTTP latency separately.
3. Start the selected drill remotely. Check pause, resume and reset during playback, then reset after a completed drill with net travel. Verify the drill stops, En Garde is reached first and the base returns to its marked starting position. Repeat after a manual adjustment and verify the base stays put. Measure response onset against the 0.5 s requirement separately from total recovery time. Record travel direction, speed and stability.
4. Check rejected commands while paused or busy. Verify the software latch in simulation and confirm that later requests cannot resume playback. Track physical emergency-stop acceptance separately under `reqUserEmergencyStop` and `reqSystemEmergencyStopBehavior`.
5. Check disabled startup and hotspot loss and recovery. Verify that the onboard interface remains usable throughout.
