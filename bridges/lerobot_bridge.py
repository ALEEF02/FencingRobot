#!/usr/bin/env python3
"""Run LeRobot behind the small JSON-lines protocol used by the C++ adapter."""

from __future__ import annotations

import argparse
import json
import logging
import math
import queue
import signal
import sys
import threading
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Callable

# Imports can dominate the first launch after a reboot.
PROTOCOL_VERSION = 1
if __name__ == "__main__":
    print(json.dumps({"protocol": PROTOCOL_VERSION, "type": "startup", "stage": "Loading LeRobot"}), flush=True)

import draccus

from lerobot.robots.fencing_robot import FencingRobot, FencingRobotConfig
from lerobot.robots.fencing_robot.session import MoveSettings, prepare_move

logger = logging.getLogger("fencing-bridge")


class ProtocolWriter:
    def __init__(self):
        self._lock = threading.Lock()

    def emit(self, message: dict) -> None:
        message = {**message, "protocol": PROTOCOL_VERSION}
        with self._lock:
            print(json.dumps(message, separators=(",", ":")), flush=True)


@dataclass(frozen=True)
class RuntimeSettings:
    control_hz: float
    counts_per_metre: float
    manual_speed_mps: float
    manual_tolerance_counts: int
    manual_timeout_margin_s: float
    arm_tolerance: float
    arm_settle_timeout_s: float
    movement_aliases: dict[str, dict[str, str]]

    @classmethod
    def from_json(cls, data: dict) -> "RuntimeSettings":
        aliases = data.get("movement_aliases")
        if not isinstance(aliases, dict) or not all(
            isinstance(aliases.get(hand), dict) for hand in ("left", "right")
        ):
            raise ValueError("movement_aliases must contain left and right objects")
        settings = cls(
            control_hz=float(data.get("control_hz", 40.0)),
            counts_per_metre=float(data.get("counts_per_metre", 1998.0)),
            manual_speed_mps=float(data.get("manual_speed_mps", 0.1)),
            manual_tolerance_counts=int(data.get("manual_tolerance_counts", 10)),
            manual_timeout_margin_s=float(data.get("manual_timeout_margin_s", 5.0)),
            arm_tolerance=float(data.get("arm_tolerance", 2.0)),
            arm_settle_timeout_s=float(data.get("arm_settle_timeout_s", 2.0)),
            movement_aliases={
                hand: {str(key): str(value) for key, value in aliases[hand].items()}
                for hand in ("left", "right")
            },
        )
        numeric_positive = (
            settings.control_hz,
            settings.counts_per_metre,
            settings.manual_speed_mps,
            settings.manual_timeout_margin_s,
            settings.arm_tolerance,
            settings.arm_settle_timeout_s,
        )
        if any(not math.isfinite(value) or value <= 0 for value in numeric_positive):
            raise ValueError("Bridge numeric settings must be finite and positive")
        if not 10 <= settings.control_hz <= 100:
            raise ValueError("control_hz must be between 10 and 100")
        if settings.manual_tolerance_counts <= 0:
            raise ValueError("manual_tolerance_counts must be positive")
        return settings


@dataclass
class ActivityClock:
    started_at: float
    paused_at: float | None = None
    paused_total: float = 0.0

    def elapsed(self, now: float) -> float:
        end = self.paused_at if self.paused_at is not None else now
        return max(0.0, end - self.started_at - self.paused_total)

    def pause(self, now: float) -> None:
        if self.paused_at is None:
            self.paused_at = now

    def resume(self, now: float) -> None:
        if self.paused_at is not None:
            self.paused_total += now - self.paused_at
            self.paused_at = None


@dataclass
class ActiveMotion:
    request_id: str | None
    move: object
    duration_s: float
    native_duration_s: float
    source: dict[str, float]
    clock: ActivityClock


@dataclass
class ActivePositioning:
    request_id: str | None
    speed_counts: int
    duration_s: float
    clock: ActivityClock


@dataclass
class ActiveManualMovement:
    request_id: str | None
    direction: int
    speed_counts: int
    clock: ActivityClock
    timeout_s: float
    targets: dict[str, int] | None = None
    dry_duration_s: float = 0.0
    returning: bool = False


class BridgeController:
    """Merge independent arm and base channels into one robot command stream."""

    def __init__(
        self,
        robot: FencingRobot,
        settings: RuntimeSettings,
        hardware_enabled: bool,
        emit: Callable[[dict], None],
        clock: Callable[[], float] = time.monotonic,
        prepare: Callable = prepare_move,
    ):
        self.robot = robot
        self.settings = settings
        self.hardware_enabled = hardware_enabled
        self.emit = emit
        self.clock = clock
        self.prepare = prepare
        self.motion: ActiveMotion | None = None
        self.positioning: ActivePositioning | None = None
        self.manual: ActiveManualMovement | None = None
        self.dry_position_counts = 0.0
        self.paused = False
        self.shutdown_requested = False

    def handle(self, request: dict) -> None:
        request_id = request.get("request_id")
        if request.get("protocol") != PROTOCOL_VERSION:
            self._respond(request_id, False, "unsupported protocol version")
            return
        operation = request.get("op")
        try:
            if operation == "check_timing":
                for index, step in enumerate(request["steps"], start=1):
                    try:
                        self._prepare_motion(step)
                    except (KeyError, TypeError, ValueError, RuntimeError, OSError) as error:
                        raise ValueError(f"Motion step {index}: {error}") from error
                origin = self._encoders()
                self._respond(request_id, True, origin=origin)
                return
            elif operation == "start_motion":
                self._start_motion(request)
            elif operation == "start_positioning":
                self._start_positioning(request)
            elif operation == "pause":
                self._pause()
            elif operation == "resume":
                self._resume()
            elif operation == "cancel":
                self._cancel(request_id)
            elif operation == "manual_axial":
                self._start_manual(request)
            elif operation == "return_to_origin":
                self._return_to_origin(request)
            elif operation == "shutdown":
                self.shutdown_requested = True
            else:
                raise ValueError(f"unsupported operation: {operation!r}")
        except (KeyError, TypeError, ValueError, RuntimeError, OSError) as error:
            logger.warning("Rejected %s request_id=%s: %s", operation, request_id, error)
            self._respond(request_id, False, str(error))
            return
        self._respond(request_id, True)

    def tick(self) -> None:
        if self.paused:
            return
        now = self.clock()
        if (self.hardware_enabled and self.manual is not None
                and self.manual.clock.elapsed(now) >= self.manual.timeout_s):
            self.robot.stop()
            expired = self.manual
            self.manual = None
            self._state("manual", "failed", "manual axial movement timed out",
                        request_id=expired.request_id, elapsed_s=expired.clock.elapsed(now))
            return
        arm_target = self._motion_target(now) if self.hardware_enabled else None
        wheel_speeds = self._wheel_speeds(now)
        has_activity = self.motion is not None or self.positioning is not None or self.manual is not None

        if self.hardware_enabled and has_activity:
            action = dict(arm_target or {})
            action["base.left_speed"] = wheel_speeds["left"]
            action["base.right_speed"] = wheel_speeds["right"]
            self.robot.send_action(action)

        command_finished_at = self.clock()
        self._finish_motion_if_ready(now, arm_target)
        self._finish_positioning_if_ready(now, command_finished_at)
        self._finish_manual_if_ready(now, wheel_speeds)

    def close(self) -> None:
        if not self.hardware_enabled:
            return
        try:
            if self.robot.drive.is_connected:
                self.robot.stop()
        finally:
            if self.robot.is_connected:
                self.robot.disconnect()

    def _prepare_motion(self, request: dict):
        movement_id = str(request["movement_id"])
        handedness = str(request["handedness"])
        if handedness not in ("left", "right"):
            raise ValueError("handedness must be left or right")
        try:
            saved_name = self.settings.movement_aliases[handedness][movement_id]
        except KeyError as error:
            raise ValueError(f"no {handedness}-hand alias for {movement_id!r}") from error
        default_duration = float(request["default_duration_s"])
        if not math.isfinite(default_duration) or default_duration <= 0:
            raise ValueError("default_duration_s must be finite and positive")
        move = self.prepare(self.robot, MoveSettings(saved_name), default_duration)
        if not math.isfinite(move.duration_s) or move.duration_s <= 0:
            raise ValueError("saved motion has an invalid duration")
        requested = float(request.get("requested_duration_s", move.duration_s))
        if not math.isfinite(requested) or requested <= 0:
            raise ValueError("requested_duration_s must be finite and positive")
        # A saved move is sampled on its native timeline below.  The requested
        # duration is the timeline exposed to the application, so hardware can
        # play the same recording faster or slower without changing its poses.
        return move, requested

    def _start_motion(self, request: dict) -> None:
        if self.motion is not None:
            raise RuntimeError("a blade motion is already running")
        if self.manual is not None:
            raise RuntimeError("manual base movement is running")
        move, duration = self._prepare_motion(request)
        if self.hardware_enabled:
            observation = self.robot.arm.get_observation()
            source = {
                key: float(observation[key]) for key in self.robot.arm.action_features
            }
        else:
            source = {key: 0.0 for key in self.robot.arm.action_features}
        self.motion = ActiveMotion(
            request.get("request_id"), move, duration, move.duration_s, source,
            ActivityClock(self.clock())
        )
        self._state("motion", "running", request_id=self.motion.request_id)

    def _start_positioning(self, request: dict) -> None:
        if self.positioning is not None:
            raise RuntimeError("positioning is already running")
        if self.manual is not None:
            raise RuntimeError("manual base movement is running")
        speed_mps = float(request["speed_mps"])
        duration_s = float(request["duration_s"])
        if not math.isfinite(speed_mps) or speed_mps == 0:
            raise ValueError("speed_mps must be finite and non-zero")
        if not math.isfinite(duration_s) or duration_s <= 0:
            raise ValueError("duration_s must be finite and positive")
        speed_counts = round(speed_mps * self.settings.counts_per_metre)
        limit = self.robot.config.drive.max_speed
        if speed_counts == 0 or abs(speed_counts) > limit:
            reason = "rounds to zero" if speed_counts == 0 else "exceeds the drive limit"
            raise ValueError(
                f"Positioning speed {speed_mps:g} m/s {reason} "
                f"({speed_counts} counts/s at counts_per_metre={self.settings.counts_per_metre:g}, "
                f"robot.drive.max_speed={limit} counts/s)"
            )
        self.positioning = ActivePositioning(
            request.get("request_id"), speed_counts, duration_s, ActivityClock(self.clock())
        )
        self._state("positioning", "running", request_id=self.positioning.request_id)

    def _encoders(self) -> dict[str, int]:
        if not self.hardware_enabled:
            return dict.fromkeys(("left", "right"), round(self.dry_position_counts))
        readings = self.robot.drive.get_encoders()
        if set(readings) != {"left", "right"} or any(type(v) is not int for v in readings.values()):
            raise ValueError("Invalid drive encoder readings")
        return readings

    @staticmethod
    def _encoder_delta(target: int, current: int) -> int:
        # RoboClaw wheel encoders wrap at 32 bits.
        return (target - current + 2**31) % 2**32 - 2**31

    def _return_to_origin(self, request: dict) -> None:
        if self.motion is not None or self.positioning is not None or self.manual is not None or self.paused:
            raise RuntimeError("Base return requires idle motion channels")
        targets = request["origin"]
        if (not isinstance(targets, dict) or set(targets) != {"left", "right"}
                or any(type(value) is not int for value in targets.values())):
            raise ValueError("Invalid drill origin")
        current = self._encoders()
        deltas = {wheel: self._encoder_delta(targets[wheel], value) for wheel, value in current.items()}
        distance = max(abs(delta) for delta in deltas.values())
        if distance <= self.settings.manual_tolerance_counts:
            self._state("manual", "succeeded", request_id=request.get("request_id"), elapsed_s=0.0)
            return
        speed = round(self.settings.manual_speed_mps * self.settings.counts_per_metre)
        if not 0 < speed <= self.robot.config.drive.max_speed:
            raise ValueError("Base return speed is outside the configured wheel limits")
        duration = distance / speed
        self.manual = ActiveManualMovement(
            request_id=request.get("request_id"), direction=1 if deltas["left"] > 0 else -1,
            speed_counts=speed, clock=ActivityClock(self.clock()),
            timeout_s=duration + self.settings.manual_timeout_margin_s,
            targets=targets, dry_duration_s=duration, returning=True,
        )
        self._state("manual", "running", request_id=self.manual.request_id)

    def _start_manual(self, request: dict) -> None:
        if self.motion is not None or self.positioning is not None or self.manual is not None:
            raise RuntimeError("manual movement requires idle motion channels")
        distance_m = float(request["distance_m"])
        if not math.isfinite(distance_m) or distance_m == 0:
            raise ValueError("distance_m must be finite and non-zero")
        delta_counts = round(distance_m * self.settings.counts_per_metre)
        speed_counts = round(self.settings.manual_speed_mps * self.settings.counts_per_metre)
        if delta_counts == 0 or speed_counts <= 0 or speed_counts > self.robot.config.drive.max_speed:
            raise ValueError("manual movement is outside the configured wheel limits")
        direction = 1 if delta_counts > 0 else -1
        targets = None
        if self.hardware_enabled:
            start = self.robot.drive.get_encoders()
            targets = {wheel: value + delta_counts for wheel, value in start.items()}
        duration = abs(distance_m) / self.settings.manual_speed_mps
        self.manual = ActiveManualMovement(
            request_id=request.get("request_id"),
            direction=direction,
            speed_counts=speed_counts,
            clock=ActivityClock(self.clock()),
            timeout_s=duration + self.settings.manual_timeout_margin_s,
            targets=targets,
            dry_duration_s=duration,
        )
        self._state("manual", "running", request_id=self.manual.request_id)

    def _pause(self) -> None:
        if self.paused:
            raise RuntimeError("bridge is already paused")
        now = self.clock()
        for activity in (self.motion, self.positioning, self.manual):
            if activity is not None:
                activity.clock.pause(now)
        self.paused = True
        if self.hardware_enabled and self.robot.drive.is_connected:
            self.robot.stop()

    def _resume(self) -> None:
        if not self.paused:
            raise RuntimeError("bridge is not paused")
        now = self.clock()
        for activity in (self.motion, self.positioning, self.manual):
            if activity is not None:
                activity.clock.resume(now)
        self.paused = False

    def _cancel(self, request_id: str | None) -> None:
        self._record_dry_travel(self.clock())
        self.motion = None
        self.positioning = None
        self.manual = None
        self.paused = False
        if self.hardware_enabled and self.robot.drive.is_connected:
            self.robot.stop()
        self._state("motion", "idle", request_id=request_id)
        self._state("positioning", "idle", request_id=request_id)
        self._state("manual", "idle", request_id=request_id)

    def _record_dry_travel(self, now: float) -> None:
        if self.hardware_enabled:
            return
        if self.positioning is not None:
            step = self.positioning
            self.dry_position_counts += step.speed_counts * min(step.duration_s, step.clock.elapsed(now))
        if self.manual is not None:
            move = self.manual
            elapsed = min(move.dry_duration_s, move.clock.elapsed(now))
            self.dry_position_counts += move.direction * move.speed_counts * elapsed

    def _motion_target(self, now: float) -> dict[str, float] | None:
        if self.motion is None:
            return None
        elapsed = min(self.motion.clock.elapsed(now), self.motion.duration_s)
        # Re-map requested time to the recording's native timeline.  This is
        # equivalent to stretching/compressing the recording while preserving
        # its spatial trajectory and final pose.
        native_elapsed = min(
            elapsed * self.motion.native_duration_s / self.motion.duration_s,
            self.motion.native_duration_s,
        )
        return self.motion.move.sample(self.motion.source, native_elapsed)

    def _wheel_speeds(self, now: float) -> dict[str, int]:
        if self.manual is not None:
            if not self.hardware_enabled:
                speed = self.manual.direction * self.manual.speed_counts
                return {"left": speed, "right": speed}
            encoders = self._encoders()
            speeds = {}
            for wheel, target in self.manual.targets.items():
                if self.manual.returning:
                    delta = self._encoder_delta(target, encoders[wheel])
                    speed = self.manual.speed_counts if delta > 0 else -self.manual.speed_counts
                    speeds[wheel] = 0 if abs(delta) <= self.settings.manual_tolerance_counts else speed
                    continue
                remaining = self.manual.direction * (target - encoders[wheel])
                speeds[wheel] = (
                    0
                    if remaining <= self.settings.manual_tolerance_counts
                    else self.manual.direction * self.manual.speed_counts
                )
            return speeds
        if self.positioning is not None and (
            self.positioning.clock.elapsed(now) < self.positioning.duration_s
        ):
            return dict.fromkeys(("left", "right"), self.positioning.speed_counts)
        return {"left": 0, "right": 0}

    def _finish_motion_if_ready(
        self, now: float, target: dict[str, float] | None
    ) -> None:
        if self.motion is None or self.motion.clock.elapsed(now) < self.motion.duration_s:
            return
        if not self.hardware_enabled:
            self._end_motion("succeeded")
            return
        observation = self.robot.arm.get_observation()
        missed = []
        for key, goal in target.items():
            actual = float(observation[key])
            error = abs(actual - goal)
            if error <= self.settings.arm_tolerance:
                continue
            if str(key) == "wrist_pitch.pos": # TODO: Temporary leway for wrist pitch due to loss in kinematic authority
                continue
            missed.append((key, goal, actual, error))
        if not missed:
            self._end_motion("succeeded")
            return
        if self.motion.clock.elapsed(now) >= (
            self.motion.duration_s + self.settings.arm_settle_timeout_s
        ):
            units = "motor degrees" if self.robot.config.arm.use_degrees else "normalized units"
            details = "; ".join(
                f"{key} target={goal:.6g} actual={actual:.6g} error={error:.6g}"
                for key, goal, actual, error in missed
            )
            self._end_motion(
                "failed",
                f"arm did not reach its saved target ({units}, tolerance={self.settings.arm_tolerance:g}): {details}",
            )

    def _end_motion(self, state: str, error: str | None = None) -> None:
        motion = self.motion
        elapsed = motion.clock.elapsed(self.clock())
        self.motion = None
        self._state("motion", state, error, request_id=motion.request_id, elapsed_s=elapsed)

    def _finish_positioning_if_ready(self, now: float, command_finished_at: float) -> None:
        positioning = self.positioning
        if positioning is None or positioning.clock.elapsed(now) < positioning.duration_s:
            return
        self._record_dry_travel(now)
        self.positioning = None
        self._state("positioning", "succeeded", request_id=positioning.request_id,
                    elapsed_s=positioning.clock.elapsed(command_finished_at))

    def _finish_manual_if_ready(self, now: float, speeds: dict[str, int]) -> None:
        if self.manual is None:
            return
        elapsed = self.manual.clock.elapsed(now)
        completed = (
            elapsed >= self.manual.dry_duration_s
            if not self.hardware_enabled
            else not any(speeds.values())
        )
        request_id = self.manual.request_id
        if completed:
            self._record_dry_travel(now)
            self.manual = None
            self._state("manual", "succeeded", request_id=request_id, elapsed_s=elapsed)

    def _respond(self, request_id, accepted: bool, error: str | None = None, *,
                 origin: dict[str, int] | None = None) -> None:
        response = {
            "type": "response",
            "request_id": request_id,
            "accepted": accepted,
        }
        if error:
            response["error"] = error
        if origin is not None:
            response["origin"] = origin
        self.emit(response)

    def _state(self, channel: str, state: str, error: str | None = None, *,
               request_id: str | None = None, elapsed_s: float | None = None) -> None:
        message = {"type": "state", "channel": channel, "state": state}
        if request_id is not None:
            message["request_id"] = request_id
        if elapsed_s is not None:
            message["elapsed_s"] = elapsed_s
        if error:
            message["error"] = error
            logger.error("%s request_id=%s failed: %s", channel, request_id, error)
        self.emit(message)


def read_requests(target: queue.SimpleQueue) -> None:
    for line in sys.stdin:
        try:
            request = json.loads(line)
            if not isinstance(request, dict):
                raise ValueError("request must be a JSON object")
            target.put(request)
        except (json.JSONDecodeError, ValueError) as error:
            target.put({"protocol": PROTOCOL_VERSION, "op": "invalid", "parse_error": str(error)})
    target.put({"protocol": PROTOCOL_VERSION, "op": "shutdown", "request_id": None})


def load_runtime(path: Path) -> tuple[FencingRobot, RuntimeSettings]:
    with path.open(encoding="utf-8") as file:
        data = json.load(file)
    if not isinstance(data, dict) or not isinstance(data.get("robot"), dict):
        raise ValueError("Bridge config must contain a robot object")
    robot_config = draccus.decode(FencingRobotConfig, data["robot"])
    return FencingRobot(robot_config), RuntimeSettings.from_json(data)


def run(config_path: Path, enable_hardware: bool) -> None:
    writer = ProtocolWriter()
    writer.emit({"type": "startup", "stage": "Reading configuration"})
    robot, settings = load_runtime(config_path)
    logger.info("Loaded %s: counts_per_metre=%g, robot.drive.max_speed=%s counts/s",
                config_path, settings.counts_per_metre, robot.config.drive.max_speed)
    calibrated = bool(robot.arm.calibration)
    hardware_enabled = enable_hardware and calibrated
    if enable_hardware and not calibrated:
        raise RuntimeError("Hardware was requested, but the configured arm has no valid calibration")
    if hardware_enabled:
        writer.emit({"type": "startup", "stage": "Connecting to hardware"})
        robot.connect(calibrate=False)
        try:
            writer.emit({"type": "startup", "stage": "Preparing robot arm"})
            robot.arm.prepare_for_motion()
        except BaseException:
            robot.disconnect()
            raise

    controller = BridgeController(robot, settings, hardware_enabled, writer.emit)
    requests: queue.SimpleQueue = queue.SimpleQueue()
    threading.Thread(target=read_requests, args=(requests,), daemon=True).start()
    stopping = threading.Event()

    def stop(signum, frame):
        stopping.set()

    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)
    writer.emit(
        {
            "type": "ready",
            "calibrated": calibrated,
            "hardware_enabled": hardware_enabled,
        }
    )

    interval = 1.0 / settings.control_hz
    next_tick = time.monotonic()
    next_heartbeat = next_tick
    try:
        while not stopping.is_set() and not controller.shutdown_requested:
            while True:
                try:
                    request = requests.get_nowait()
                except queue.Empty:
                    break
                controller.handle(request)
            controller.tick()
            now = time.monotonic()
            if now >= next_heartbeat:
                writer.emit({"type": "heartbeat"})
                next_heartbeat = now + 0.5
            next_tick = max(next_tick + interval, now)
            time.sleep(max(0.0, next_tick - time.monotonic()))
    except BaseException as error:
        writer.emit({"type": "state", "channel": "motion", "state": "failed", "error": str(error)})
        writer.emit(
            {"type": "state", "channel": "positioning", "state": "failed", "error": str(error)}
        )
        raise
    finally:
        controller.close()


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--config", type=Path, required=True)
    parser.add_argument("--enable-hardware", action="store_true")
    parser.add_argument("--log-level", default="INFO")
    args = parser.parse_args()
    logging.basicConfig(level=args.log_level, stream=sys.stderr)
    run(args.config, args.enable_hardware)


if __name__ == "__main__":
    main()
