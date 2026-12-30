# LeRobot bridge protocol

`LeRobotMotionAdapter` starts one long-running Python bridge with `QProcess`. Standard input and output carry one compact JSON object per line; standard error is reserved for logs. Every message contains `"protocol": 1`.

## Startup and liveness

The bridge may emit progress messages while importing dependencies, reading configuration, connecting to hardware and preparing the arm.

```json
{"protocol":1,"type":"startup","stage":"Loading LeRobot"}
```

Only a `ready` message completes startup. Progress messages are optional and do not reset the 15-second deadline. A hardware launch requires both `calibrated` and `hardware_enabled` to be true.

A dry-run response can look like this.

```json
{"protocol":1,"type":"ready","calibrated":true,"hardware_enabled":false}
```

`calibrated` reports whether LeRobot found an existing arm calibration. `hardware_enabled` is true only when `--enable-hardware` was supplied and calibration was present. The bridge emits a heartbeat about every 500 ms:

```json
{"protocol":1,"type":"heartbeat"}
```

The UI polls startup without blocking the Qt event loop. It shows the last stage, launch or exit errors and up to 16 KiB of recent standard error output on request. Logs also go to the terminal. The timing preflight, heartbeat and graceful shutdown deadlines remain 5 seconds, 3 seconds and 1 second respectively. A malformed bridge message, wrong protocol version, heartbeat timeout, or child exit makes the adapter unhealthy and changes active motion and positioning channels to `failed`.

## Requests

Every request has a string `request_id`. The adapter supports:

```json
{"protocol":1,"request_id":"0","op":"check_timing","steps":[{"movement_id":"cut_3","handedness":"right","default_duration_s":1.5,"requested_duration_s":1.5}]}
{"protocol":1,"request_id":"1","op":"start_motion","movement_id":"cut_3","handedness":"right","default_duration_s":1.5,"requested_duration_s":1.5}
{"protocol":1,"request_id":"2","op":"start_positioning","speed_mps":0.2,"duration_s":3.0}
{"protocol":1,"request_id":"3","op":"pause"}
{"protocol":1,"request_id":"4","op":"resume"}
{"protocol":1,"request_id":"5","op":"cancel"}
{"protocol":1,"request_id":"6","op":"manual_axial","distance_m":0.5}
{"protocol":1,"request_id":"7","op":"shutdown"}
```

The adapter calls `check_timing` before either lane starts. It resolves each recording for the selected hand and identifies the first unavailable occurrence in its response. Both dry-run and hardware playback use `requested_duration_s` as the occurrence duration. Hardware playback remaps elapsed requested time to the recording's native timeline, stretching or compressing the prerecorded trajectory while preserving its start and final poses. A missing recording or invalid duration rejects the request.

While `check_timing` is pending the application reports `Starting` and polls for a response on each tick. Playback begins only after a successful matching response. Cancellation or a software stop invalidates that request. A timeout or rejection fails the pending start.

A successful `check_timing` response includes `origin` with the left and right encoder counts. The adapter commits the snapshot when playback begins. Reset cancels active playback, runs the configured En Garde motion and waits for success. If a base return is due, the adapter sends `return_to_origin` with that snapshot. The bridge reports progress on the manual channel, using the configured manual speed, wheel tolerance and timeout margin. Each wheel stops within its own encoder tolerance. Dry-run integrates signed travel over active time, including partial steps. A bridge that omits the required snapshot reports a base-return failure. Deploy the application and bridge together.

Motion and positioning are separate concurrent channels. `pause`, `resume`, and `cancel` affect both. Manual axial movement requires both channels to be idle. Manual rotation is rejected in C++ and has no bridge operation.

The bridge acknowledges whether it accepted each request:

```json
{"protocol":1,"type":"response","request_id":"1","accepted":true}
{"protocol":1,"type":"response","request_id":"2","accepted":false,"error":"positioning is already running"}
```

`ForExecutingRobotMotion::start()` means that a request was queued to a healthy child. A later asynchronous rejection changes that channel to `failed`; completion is always observed by polling.

## State reports

The bridge reports channel changes independently:

```json
{"protocol":1,"type":"state","channel":"motion","state":"running","request_id":"1"}
{"protocol":1,"type":"state","channel":"positioning","state":"succeeded","request_id":"2","elapsed_s":3.02}
{"protocol":1,"type":"state","channel":"motion","state":"failed","request_id":"1","elapsed_s":3.51,"error":"arm did not reach its saved target"}
```

Channels are `motion`, `positioning`, and `manual`. States are `idle`, `running`, `succeeded`, and `failed`. The C++ port exposes independent feedback for each channel. Manual running and terminal events echo the `manual_axial` request ID. The application blocks further manual moves and drill starts while that move is active.

Motion and positioning completion events echo the start request ID. The adapter checks that ID against the current occurrence on the same lane. The bridge measures elapsed seconds on its monotonic clock, excluding pauses. For hardware motion, the interval includes the final arm observation. For timed positioning, it ends when the bridge returns from sending the final base command. Dry-run measures the active interval on the bridge clock without sending commands.

The completed-drill report compares the requested duration with both the backend measurement and the interval observed by the application. Each measurement uses its own clock. A late application poll can increase the application interval even when the backend reports on-time completion. Older protocol-1 bridges can omit timing metadata. The report then uses the application observation alone.

## Bridge execution rules

The bridge loads `FencingRobotConfig` with the local LeRobot installation. At each control tick it combines the current arm target and wheel speeds into one `FencingRobot.send_action()` call. Saved recordings retain their native LeRobot duration internally, while playback maps that timeline to the requested occurrence duration. `default_duration_s` is used by LeRobot for an untimed pose/keyframe sequence and is not a hardware timing restriction.

Movement IDs are resolved through separate `movement_aliases.left` and `movement_aliases.right` maps before actuation. Positioning speed is converted with `counts_per_metre`, and positioning stops after `duration_s`. Pause freezes every active channel clock, and pause or cancellation stops the wheels. EOF, signals, exceptions, and orderly shutdown also disconnect the hardware.

Dry-run is the default. It loads configuration and saved motions and exercises the same protocol state machine without connecting to hardware. Hardware use requires the explicit `--enable-hardware` bridge argument and an existing LeRobot calibration; the bridge connects with `calibrate=False` and never starts an interactive calibration.
