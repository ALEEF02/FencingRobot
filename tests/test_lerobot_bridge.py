import importlib.util
import sys
import types
import unittest
from unittest.mock import Mock, patch
from dataclasses import dataclass, replace
from pathlib import Path


def load_bridge_module():
    draccus = types.ModuleType("draccus")
    draccus.decode = lambda cls, data: data
    sys.modules["draccus"] = draccus

    lerobot = types.ModuleType("lerobot")
    robots = types.ModuleType("lerobot.robots")
    fencing_robot = types.ModuleType("lerobot.robots.fencing_robot")
    session = types.ModuleType("lerobot.robots.fencing_robot.session")

    class PlaceholderRobot:
        pass

    class PlaceholderConfig:
        pass

    @dataclass
    class MoveSettings:
        name: str
        duration_s: float | None = None

    fencing_robot.FencingRobot = PlaceholderRobot
    fencing_robot.FencingRobotConfig = PlaceholderConfig
    session.MoveSettings = MoveSettings
    session.prepare_move = lambda *args: None
    sys.modules["lerobot"] = lerobot
    sys.modules["lerobot.robots"] = robots
    sys.modules["lerobot.robots.fencing_robot"] = fencing_robot
    sys.modules["lerobot.robots.fencing_robot.session"] = session

    path = Path(__file__).parents[1] / "bridges" / "lerobot_bridge.py"
    spec = importlib.util.spec_from_file_location("lerobot_bridge_under_test", path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module


bridge = load_bridge_module()


class FakeClock:
    def __init__(self):
        self.now = 0.0

    def __call__(self):
        return self.now


class FakeArm:
    def __init__(self):
        self.action_features = {"joint.pos": float}
        self.observation = {"joint.pos": 0.0}
        self.calibration = {"joint": object()}

    def get_observation(self):
        return dict(self.observation)

    def prepare_for_motion(self):
        return dict(self.observation)


class FakeDrive:
    def __init__(self):
        self.is_connected = True
        self.encoders = {"left": 0, "right": 0}

    def get_encoders(self):
        return dict(self.encoders)


class FakeRobot:
    def __init__(self):
        self.arm = FakeArm()
        self.drive = FakeDrive()
        self.config = types.SimpleNamespace(
            arm=types.SimpleNamespace(use_degrees=True),
            drive=types.SimpleNamespace(max_speed=500)
        )
        self.is_connected = True
        self.actions = []
        self.stop_calls = 0
        self.disconnected = False

    def send_action(self, action):
        self.actions.append(dict(action))
        if "joint.pos" in action:
            self.arm.observation["joint.pos"] = action["joint.pos"]
        self.drive.encoders["left"] += int(action.get("base.left_speed", 0) / 10)
        self.drive.encoders["right"] += int(action.get("base.right_speed", 0) / 10)
        return dict(action)

    def stop(self):
        self.stop_calls += 1

    def disconnect(self):
        self.disconnected = True
        self.is_connected = False


class PreparedMove:
    duration_s = 2.0

    @staticmethod
    def sample(source, elapsed):
        return {"joint.pos": min(20.0, elapsed * 10.0)}


class BridgeControllerTests(unittest.TestCase):
    def setUp(self):
        self.clock = FakeClock()
        self.robot = FakeRobot()
        self.messages = []
        self.prepared_names = []
        self.settings = bridge.RuntimeSettings(
            control_hz=40.0,
            counts_per_metre=2000.0,
            manual_speed_mps=0.1,
            manual_tolerance_counts=10,
            manual_timeout_margin_s=5.0,
            arm_tolerance=0.1,
            arm_settle_timeout_s=1.0,
            movement_aliases={
                "left": {"cut_3": "cut3_left"},
                "right": {"cut_3": "cut3"},
            },
        )

        def prepare(robot, move_settings, default_duration):
            self.prepared_names.append((move_settings.name, default_duration))
            return PreparedMove()

        self.controller = bridge.BridgeController(
            self.robot,
            self.settings,
            True,
            self.messages.append,
            clock=self.clock,
            prepare=prepare,
        )

    def request(self, operation, **values):
        self.controller.handle(
            {
                "protocol": bridge.PROTOCOL_VERSION,
                "request_id": str(len(self.messages) + 1),
                "op": operation,
                **values,
            }
        )

    def test_startup_with_hardware_requires_calibration(self):
        self.robot.arm.calibration = {}
        with patch.object(bridge, "load_runtime", return_value=(self.robot, self.settings)), \
                patch.object(bridge.ProtocolWriter, "emit") as emit:
            with self.assertRaisesRegex(RuntimeError, "no valid calibration"):
                bridge.run(Path("unused.json"), True)
            emit.assert_called_once_with({"type": "startup", "stage": "Reading configuration"})

    def test_startup_disconnects_if_arm_preparation_fails(self):
        self.robot.connect = Mock()
        self.robot.arm.prepare_for_motion = Mock(side_effect=RuntimeError("arm unavailable"))
        with patch.object(bridge, "load_runtime", return_value=(self.robot, self.settings)), \
                patch.object(bridge.ProtocolWriter, "emit") as emit:
            with self.assertRaisesRegex(RuntimeError, "arm unavailable"):
                bridge.run(Path("unused.json"), True)
            self.robot.connect.assert_called_once_with(calibrate=False)
            self.assertTrue(self.robot.disconnected)
            self.assertEqual(emit.call_args.args[0], {"type": "startup", "stage": "Preparing robot arm"})

    def test_return_uses_actual_wheel_travel_and_stops_each_wheel_at_origin(self):
        self.robot.drive.encoders = {"left": 430, "right": -140}
        self.request("check_timing", steps=[])
        origin = self.messages[-1]["origin"]
        self.request("start_positioning", speed_mps=0.1, duration_s=4)
        self.robot.drive.encoders.update(left=470, right=-120)
        self.request("cancel")
        self.request("return_to_origin", origin=origin)
        self.controller.tick()
        self.assertEqual(self.robot.actions[-1], {"base.left_speed": -200, "base.right_speed": -200})
        self.controller.tick()
        self.assertEqual(self.robot.actions[-1], {"base.left_speed": -200, "base.right_speed": 0})
        self.controller.tick()
        self.assertEqual(self.robot.drive.encoders, origin)
        self.assertEqual(self.messages[-1]["state"], "succeeded")
        self.request("return_to_origin", origin=origin)
        self.assertIsNone(self.controller.manual)
        self.assertEqual(self.messages[-2]["state"], "succeeded")

    def test_return_timeout_stops_base_and_reports_failure(self):
        self.request("return_to_origin", origin={"left": 200, "right": 200})
        self.clock.now = 7.0
        self.controller.tick()
        self.assertEqual(self.messages[-1]["state"], "failed")
        self.assertEqual(self.robot.stop_calls, 1)
        self.assertIsNone(self.controller.manual)
        self.assertEqual(self.robot.actions, [])

    def test_dry_return_includes_partial_reverse_travel_and_excludes_pause(self):
        self.controller.hardware_enabled = False
        self.request("check_timing", steps=[])
        origin = self.messages[-1]["origin"]
        self.request("start_positioning", speed_mps=-0.2, duration_s=5)
        self.clock.now = 0.5
        self.request("pause")
        self.clock.now += 10
        self.request("cancel")
        self.request("return_to_origin", origin=origin)
        self.assertAlmostEqual(self.controller.manual.dry_duration_s, 1.0)
        self.clock.now += 1
        self.controller.tick()
        self.assertEqual(self.controller.dry_position_counts, 0)
        self.assertEqual(self.robot.actions, [])

    def test_manual_feedback_identifies_each_request(self):
        for distance in (-0.01, 0.01):
            self.request("manual_axial", distance_m=distance)
            running = self.messages[-2]
            self.assertEqual(running["state"], "running")
            self.controller.tick()
            self.clock.now += 0.1
            self.controller.tick()
            finished = self.messages[-1]
            self.assertEqual(finished["state"], "succeeded")
            self.assertEqual(finished["request_id"], running["request_id"])
            self.assertAlmostEqual(finished["elapsed_s"], 0.1)

    def test_positioning_rejection_logs_signed_counts_and_configured_limit(self):
        self.controller.settings = replace(self.settings, counts_per_metre=1998.0)
        for speed, counts in [(0.3, 599), (-0.3, -599), (0.0001, 0)]:
            with self.subTest(speed=speed), self.assertLogs("fencing-bridge", "WARNING") as logs:
                self.request("start_positioning", speed_mps=speed, duration_s=1.0)
                reply = self.messages[-1]
                self.assertFalse(reply["accepted"])
                self.assertIsNone(self.controller.positioning)
                self.assertIn(f"{speed} m/s", reply["error"])
                self.assertIn(f"({counts} counts/s", reply["error"])
                self.assertIn("counts_per_metre=1998", reply["error"])
                self.assertIn("robot.drive.max_speed=500", reply["error"])
                self.assertIn("rounds to zero" if not counts else "exceeds", reply["error"])
                self.assertIn(f"start_positioning request_id={reply['request_id']}", logs.output[0])
                self.assertIn(reply["error"], logs.output[0])
        self.assertEqual(self.robot.actions, [])

    def test_combines_full_motion_and_positioning(self):
        self.request(
            "start_motion",
            movement_id="cut_3",
            handedness="right",
            default_duration_s=1.0,
        )
        self.request("start_positioning", speed_mps=0.15, duration_s=1.0)
        self.assertEqual(self.prepared_names, [("cut3", 1.0)])

        self.clock.now = 0.5
        self.controller.tick()
        self.assertEqual(self.robot.actions[-1]["base.left_speed"], 300)
        self.assertIn("joint.pos", self.robot.actions[-1])

        self.clock.now = 1.1
        self.controller.tick()
        self.assertIsNotNone(self.controller.motion)
        self.assertIsNone(self.controller.positioning)

        self.clock.now = 2.1
        self.controller.tick()
        self.assertIsNone(self.controller.motion)
        states = [(message.get("channel"), message.get("state")) for message in self.messages]
        self.assertIn(("positioning", "succeeded"), states)
        self.assertIn(("motion", "succeeded"), states)
        completed = {m["channel"]: m for m in self.messages if m.get("state") == "succeeded"}
        starts = {m["channel"]: m for m in self.messages if m.get("state") == "running"}
        for lane, elapsed in (("motion", 2.1), ("positioning", 1.1)):
            self.assertEqual(completed[lane]["request_id"], starts[lane]["request_id"])
            self.assertAlmostEqual(completed[lane]["elapsed_s"], elapsed)

    def test_left_alias_and_pause_freeze_elapsed_time(self):
        self.request(
            "start_motion",
            movement_id="cut_3",
            handedness="left",
            default_duration_s=1.5,
        )
        self.request("start_positioning", speed_mps=0.1, duration_s=1.0)
        self.assertEqual(self.prepared_names[0], ("cut3_left", 1.5))
        self.clock.now = 0.5
        self.request("pause")
        self.clock.now = 5.5
        self.request("resume")
        self.controller.tick()
        self.assertAlmostEqual(self.robot.actions[-1]["joint.pos"], 5.0)
        self.assertIsNotNone(self.controller.positioning)
        self.assertEqual(self.robot.stop_calls, 1)
        self.clock.now = 7.2
        self.controller.tick()
        completed = [m for m in self.messages if m.get("state") == "succeeded"]
        self.assertEqual(len(completed), 2)
        for report in completed:
            self.assertAlmostEqual(report["elapsed_s"], 2.2)

    def test_missing_hand_alias_is_rejected_before_motion(self):
        self.request(
            "start_motion",
            movement_id="parry_4",
            handedness="left",
            default_duration_s=1.0,
        )
        self.assertIsNone(self.controller.motion)
        self.assertFalse(self.messages[-1]["accepted"])

    def test_requested_duration_is_allowed_for_hardware_playback(self):
        step = dict(movement_id="cut_3", handedness="left", default_duration_s=1.5,
                    requested_duration_s=2.0)
        self.request("check_timing", steps=[step, {**step, "requested_duration_s": 1.5}])
        self.assertTrue(self.messages[-1]["accepted"])
        self.assertIsNone(self.controller.motion)
        self.assertEqual(self.robot.actions, [])

    def test_hardware_playback_stretches_and_compresses_native_timeline(self):
        for requested, expected_native_elapsed in ((4.0, 1.0), (1.0, 1.0)):
            self.clock.now = 0.0
            self.request(
                "start_motion", movement_id="cut_3", handedness="right",
                default_duration_s=1.5, requested_duration_s=requested,
            )
            self.clock.now = requested / 2.0
            self.controller.tick()
            self.assertAlmostEqual(
                self.robot.actions[-1]["joint.pos"], expected_native_elapsed * 10.0
            )
            self.clock.now = requested
            self.controller.tick()
            self.assertIsNone(self.controller.motion)

    def test_dry_run_observes_requested_duration(self):
        self.controller.hardware_enabled = False
        for requested in (1.1, 3.3):
            step = dict(movement_id="cut_3", handedness="right", default_duration_s=1.5,
                        requested_duration_s=requested)
            self.request("check_timing", steps=[step])
            self.assertTrue(self.messages[-1]["accepted"])
            self.request("start_motion", **step)
            self.clock.now += requested - 0.01
            self.controller.tick()
            self.assertIsNotNone(self.controller.motion)
            self.clock.now += 0.011
            self.controller.tick()
            self.assertIsNone(self.controller.motion)
            completed = self.messages[-1]
            self.assertEqual(completed["state"], "succeeded")
            self.assertAlmostEqual(completed["elapsed_s"], requested + 0.001)
        self.assertEqual(self.robot.actions, [])

    def test_elapsed_includes_final_observation(self):
        self.request("start_motion", movement_id="cut_3", handedness="right", default_duration_s=2)
        def delayed_observation():
            self.clock.now += 0.25
            return dict(self.robot.arm.observation)
        self.robot.arm.get_observation = delayed_observation
        self.clock.now = 2.0
        self.controller.tick()
        self.assertEqual(self.messages[-1]["state"], "succeeded")
        self.assertAlmostEqual(self.messages[-1]["elapsed_s"], 2.25)

    def test_timeout_reports_only_motors_still_outside_tolerance(self):
        self.request("start_motion", movement_id="cut_3", handedness="right", default_duration_s=2)
        self.controller.motion.move.sample = lambda source, elapsed: {
            "shoulder_yaw.pos": 30.0, "elbow_pitch.pos": -10.5, "wrist_pitch.pos": 0.0,
        }
        self.robot.arm.observation = {
            "shoulder_yaw.pos": 0.0, "elbow_pitch.pos": 0.0, "wrist_pitch.pos": 1.0,
        }
        self.clock.now = 2.0
        with self.assertNoLogs("fencing-bridge", "ERROR"):
            self.controller.tick()
        self.assertIsNotNone(self.controller.motion)
        self.robot.arm.observation = {
            "shoulder_yaw.pos": 27.75, "elbow_pitch.pos": -12.0, "wrist_pitch.pos": 0.1,
        }
        self.clock.now = 3.1
        with self.assertLogs("fencing-bridge", "ERROR") as logs:
            self.controller.tick()
        self.assertEqual(self.messages[-1]["state"], "failed")
        self.assertAlmostEqual(self.messages[-1]["elapsed_s"], 3.1)
        error = self.messages[-1]["error"]
        self.assertIn("arm did not reach its saved target (motor degrees, tolerance=0.1)", error)
        self.assertIn("shoulder_yaw.pos target=30 actual=27.75 error=2.25", error)
        self.assertIn("elbow_pitch.pos target=-10.5 actual=-12 error=1.5", error)
        self.assertNotIn("wrist_pitch", error)
        self.assertEqual(len(logs.output), 1)
        self.assertIn(error, logs.output[0])

    def test_timeout_uses_normalized_units_when_degrees_disabled(self):
        self.robot.config.arm.use_degrees = False
        self.request("start_motion", movement_id="cut_3", handedness="right", default_duration_s=2)
        self.robot.arm.get_observation = lambda: {"joint.pos": 0.0}
        self.clock.now = 3.1
        with self.assertLogs("fencing-bridge", "ERROR"):
            self.controller.tick()
        self.assertIn("normalized units", self.messages[-1]["error"])
        self.assertIn("joint.pos target=20 actual=0 error=20", self.messages[-1]["error"])

    def test_cancel_and_cleanup_stop_hardware(self):
        self.request("start_positioning", speed_mps=-0.1, duration_s=2.0)
        self.request("cancel")
        self.assertIsNone(self.controller.positioning)
        self.assertGreaterEqual(self.robot.stop_calls, 1)
        self.controller.close()
        self.assertTrue(self.robot.disconnected)


if __name__ == "__main__":
    unittest.main()
