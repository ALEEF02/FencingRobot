# High-level requirements-to-scaffold map

This is a **starter map, not a compliance claim**. The project requirements use MoSCoW priorities; only the simulation behavior listed below exists. No acceptance test involving real motors, humans, batteries, safety, positioning accuracy or timing can pass yet.

| Requirement(s) | Intended component(s) | Starter coverage |
|---|---|---|
| `reqUserCreateDrills`, `reqUserPerformDrills`, `reqFunctionalDrillSequence` | ForManagingDrills, MainWindow, Drill manager/orchestrator | Composer supports per-occurrence motion duration, disjoint blocks on each lane, and saving and reloading a drill. Core and Qt tests exercise scheduled playback with simulated time. |
| `reqUserAxialMovement` | Independent positioning steps, ForExecutingRobotMotion | Simulation tests cover a positioning step spanning two motions, lane-local resizing, and pausing with only positioning active. Physical timing is unverified. |
| `reqUserRotationalMovement`, `reqSystemMobileBaseCapability` | ForDrillOperation, motion adapter | Method signature only; no 360-degree/2s or speed test |
| `reqUserRemoteDrillControl`, `reqUserRemoteDistanceOverride`, `reqSystemRemoteInterface` | [HTTP remote adapter](REMOTE_API.md), ForDrillOperation, ForMonitoringRobot | Loopback tests cover start, pause, resume, reset, signed axial moves and software stop. Physical 6 m / 0.5 s checks, return accuracy and speed/stability limits pending. |
| `reqUserEmergencyStop`, `reqSystemEmergencyStopBehavior` | Safety coordinator, ForEnteringSafePowerState | Demo latch ONLY; physical safety and precise semantics unresolved |
| `reqSystemBasicMotions` | Movement definitions + motion backend | Six names only; no joint trajectories, accuracy or timing |
| `reqSystemIntermittentPosition`, `reqSystemRestingPosition` | MotionOrchestrator | Demo en-garde between motions and after normal finish; safe cancellation recovery TODO |
| `reqSystemDrillRequiredEnergy`, `reqSystemDrillInsufficientPower`, `reqSystemQueryPower` | Read power, energy estimator, readiness policy | Fake power & deliberately invented estimate; no compliance |
| `reqSystemHandednessConfiguration`, `reqSystemHandednessValidation`, `reqUserChangeHand` | ForConfiguringRobot, persistence, safety | Logical selection only; no mechanical sensing or real validation |
| `reqSystemCalibration`, `reqUserCalibration` | ForConfiguringRobot, ForCalibratingMotionHardware | Simulated success flag only; range calibration not implemented |
| `reqUserSystemCheck`, `reqSystemSystemCheck`, `reqUserPowerCheck` | ForMonitoringRobot, health/power adapters | Fake status only |
| `reqUserAddMoves`, `reqFunctionalCreateMoves` | ForAuthoringMovements, future movement editor | Intentionally rejects; Could |
| `reqFunctionalMotionTransitions`, `reqFunctionalCustomMotionTransition` | MotionOrchestrator / movement library | TODO; Could |
| `reqSystemPowerOnOff`, `reqUserPowerOnOff`, `reqSystemCharge`, `reqUserCharge`, `reqSystemChargeIndicator` | External physical power subsystem | Outside software starter |
| `reqSystemContactSafety`, `reqSystemElectricalSafety`, `reqSystemTargetStrikableGeometry`, `reqUserTargetShape` | Hardware and independent safety engineering | Outside software starter |
| `reqSystemUserInterface` | Qt Widget main window | UI shell only; usability / placement tests missing |

**Important:** The requirement text still contains TBD limits for contact forces, timing, target dimensions and emergency response. Those cannot be silently replaced with guessed values.
