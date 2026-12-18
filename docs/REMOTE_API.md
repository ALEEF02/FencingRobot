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
| `POST /api/v1/drill/pause` | Pause a running drill |
| `POST /api/v1/drill/resume` | Resume a paused drill |
| `POST /api/v1/drill/restart` | Repeat the last executed drill under the same rules as the onboard Restart button |
| `POST /api/v1/manual/axial` | Send one signed distance in metres, e.g. `{"distance_m":-0.15}` |
| `POST /api/v1/emergency-stop` | Latch the software stop, cancel pending playback and request backend cancellation and safe power |

Select and start the first drill on board. Restart can interrupt a running or paused drill and can repeat a completed, cancelled or failed run subject to readiness checks. While LeRobot checks a schedule, the state is `Starting`. The run number advances when playback begins. Onboard cancellation and software stop invalidate pending starts.

Axial adjustments require `Idle`, `Completed`, `Cancelled` or `Failed` with no manual move active. Positive distances move forward and negative distances move backward. The permitted magnitude is greater than zero and at most one metre. The backend controls speed. Poll status for `manual_state` → `Idle`, `Running`, `Succeeded` or `Failed`. A running manual move blocks other moves and drill starts. Each POST is a separate command. Check status before retrying after a connection failure.

The software stop sets `EmergencyStopped` and prevents further movement requests. The safe-power adapter is a demonstration placeholder. An HTTP response confirms the software latch only. Physical stopping, power isolation and reset behavior require separate validation.

## Examples

For a local test, launch the simulator with `--remote-address=127.0.0.1`. Use the onboard controls to configure handedness, simulate calibration and start a drill.

```sh
api=http://127.0.0.1:8080/api/v1
curl "$api/status"
curl -H 'Content-Type: application/json' -d '{}' "$api/drill/pause"
curl -H 'Content-Type: application/json' -d '{}' "$api/drill/resume"
curl -H 'Content-Type: application/json' -d '{}' "$api/drill/restart"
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
| 202 | Preflight or manual execution pending |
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
3. Check pause, resume and restart during an active drill. Check forward and backward adjustments between drills. Each command must produce its required response within 0.5 seconds. Record travel direction, speed and stability. The project still needs to define the speed and stability acceptance limits.
4. Check rejected commands while paused or busy. Verify the software latch in simulation and confirm that later requests cannot resume playback. Track physical emergency-stop acceptance separately under `reqUserEmergencyStop` and `reqSystemEmergencyStopBehavior`.
5. Check disabled startup and hotspot loss and recovery. Verify that the onboard interface remains usable throughout.
