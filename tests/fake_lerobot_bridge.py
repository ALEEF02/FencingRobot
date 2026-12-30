#!/usr/bin/env python3
"""Harmless protocol peer used by the C++ adapter tests."""

import argparse
import json
import os
import sys
import threading
import time

PROTOCOL = 1
write_lock = threading.Lock()
stopping = threading.Event()


def emit(message):
    message["protocol"] = PROTOCOL
    with write_lock:
        print(json.dumps(message, separators=(",", ":")), flush=True)


def heartbeat_loop(enabled):
    while enabled and not stopping.wait(0.02):
        emit({"type": "heartbeat"})


def complete_later(channel, delay, request_id, elapsed):
    def complete():
        if not stopping.is_set():
            emit({"type": "state", "channel": channel, "state": "succeeded",
                  "request_id": request_id, "elapsed_s": elapsed})

    timer = threading.Timer(delay, complete)
    timer.daemon = True
    timer.start()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--mode", default="normal")
    parser.add_argument("--enable-hardware", action="store_true")  # Always report dry-run.
    args = parser.parse_args()

    if args.mode == "early-exit":
        print("Permission denied opening arm port", file=sys.stderr, flush=True)
        return 3
    if args.mode in ("cold-start", "timeout", "staged"):
        emit({"type": "startup", "stage": "Loading LeRobot"})
        time.sleep({"cold-start": 5.2, "timeout": 2.0, "staged": 0.3}[args.mode])
    if args.mode == "bad-start":
        print("invalid", flush=True)
    emit({"type": "ready", "calibrated": True, "hardware_enabled": False})
    threading.Thread(
        target=heartbeat_loop,
        args=(args.mode != "no-heartbeat",),
        daemon=True,
    ).start()

    previous_motion_id = None
    for line in sys.stdin:
        request = json.loads(line)
        operation = request.get("op")
        request_id = request.get("request_id")
        if operation == "check_timing":
            if args.mode == "no-timing-reply":
                continue
            if args.mode == "slow-timing":
                time.sleep(0.1)
            steps = request["steps"]
            supported = all(step["requested_duration_s"] > 0 for step in steps)
            emit({"type": "response", "request_id": request_id, "accepted": supported,
                  "origin": {"left": 72, "right": -23},
                  "error": "Unsupported duration" if not supported else ""})
            continue
        if operation == "shutdown":
            emit({"type": "response", "request_id": request_id, "accepted": True})
            stopping.set()
            return
        if operation == "start_motion" and args.mode == "exit-on-start":
            os._exit(3)
        if operation == "start_motion" and args.mode == "malformed":
            with write_lock:
                print("{not-json", flush=True)
            continue
        if operation == "start_motion" and args.mode == "reject-motion":
            emit(
                {
                    "type": "response",
                    "request_id": request_id,
                    "accepted": False,
                    "error": "unknown saved move",
                }
            )
            continue

        if operation == "start_positioning" and args.mode == "reject-positioning":
            emit({"type": "response", "request_id": request_id, "accepted": False,
                  "error": "drive limit exceeded (-599 counts/s, robot.drive.max_speed=500 counts/s)"})
            continue
        if operation == "return_to_origin" and request["origin"] != {"left": 72, "right": -23}:
            emit({"type": "response", "request_id": request_id, "accepted": False,
                  "error": "wrong origin"})
            continue
        if operation == "manual_axial" and args.mode == "reject-manual":
            emit({"type": "response", "request_id": request_id, "accepted": False,
                  "error": "manual rejected"})
            continue
        emit({"type": "response", "request_id": request_id, "accepted": True})
        if operation == "start_motion":
            if args.mode == "stale" and previous_motion_id:
                emit({"type": "state", "channel": "motion", "state": "succeeded",
                      "request_id": previous_motion_id, "elapsed_s": 999})
                # Let the adapter poll after receiving the stale result.
                time.sleep(0.12)
            previous_motion_id = request_id
            emit({"type": "state", "channel": "motion", "state": "running", "request_id": request_id})
            if args.mode == "fail-motion":
                emit({"type": "state", "channel": "motion", "state": "failed",
                      "request_id": request_id,
                      "error": "arm did not reach its saved target (motor degrees, tolerance=2): "
                               "shoulder_yaw.pos target=30 actual=27.75 error=2.25"})
                continue
            if args.mode != "no-heartbeat":
                if args.mode == "legacy":
                    emit({"type": "state", "channel": "motion", "state": "succeeded"})
                else:
                    elapsed = -1 if args.mode == "invalid-elapsed" else 1.73
                    complete_later("motion", 0.08, request_id, elapsed)
        elif operation == "start_positioning":
            emit({"type": "state", "channel": "positioning", "state": "running"})
            complete_later("positioning", 0.18, request_id, 0.51)
        elif operation in ("manual_axial", "return_to_origin"):
            emit({"type": "state", "channel": "manual", "state": "running", "request_id": request_id})
            emit({"type": "state", "channel": "manual", "state": "failed", "request_id": "stale"})
            complete_later("manual", 0.03, request_id, 0.03)
        elif operation == "cancel":
            emit({"type": "state", "channel": "motion", "state": "idle", "request_id": request_id})
            emit({"type": "state", "channel": "positioning", "state": "idle", "request_id": request_id})


if __name__ == "__main__":
    sys.exit(main())
