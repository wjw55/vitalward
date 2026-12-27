# VitalWard

**A cuff-calibrated upper-arm blood-pressure research prototype.**

VitalWard explores whether an optical pulse sensor and motion sensing can support more frequent blood-pressure (BP) estimates between routine cuff checks. Built for NUS CDE3301 with input from Alexandra Hospital (AH), it combines a wearable band, wireless acquisition, laptop-based processing and a local dashboard.

The CDE3301 project is complete. BP estimation remains experimental. Continue routine cuff measurements and do not use this prototype for clinical decisions.

## Prototype

![VitalWard local dashboard beside the assembled upper-arm prototype with a black housing and blue strap](docs/images/vitalward-prototype-dashboard.png)

*Actual prototype and dashboard. The screenshot shows the opt-in experimental 30-second mode and a held estimate labelled “Last validated”; that interface label does not establish clinical validation or a fresh measurement.*

The wearable integrates a MAX30102 optical pulse sensor, an ADXL345 accelerometer, a Seeed Studio XIAO ESP32-S3 and a rechargeable battery in a layered 3D-printed housing.

Both sensors sample at a nominal 100 Hz. A laptop receives data over USB or BLE and estimates BP changes relative to an initial cuff reading. The standard live policy needs 85 seconds of continuous stationary data. Movement clears the usable buffer. The 30-second policy is experimental.

## Evidence and limitations

In the AH feasibility study with 12 staff, the model reduced diastolic error but increased systolic error compared with calibration alone. See [reported results, limitations and future work](docs/archive/project_results.md). Physical validation of the MAX30102 interrupt remains [pending](docs/rtos_validation.md#bench-checklist).

## Quick start

For a demonstration, use the browser dashboard. Run the following from this repository's root with Python available:

```powershell
python -m pip install numpy pandas scipy matplotlib scikit-learn pyserial joblib -r requirements-dashboard.txt -r requirements-ble.txt
python tools/view_live_bp_dashboard.py
```

The dashboard is display-only and saves no recordings. It opens at <http://127.0.0.1:8765>. Power the prototype, choose USB serial or BLE, and select the device. For BLE, the device advertises as `PPG-LOGGER-XXXXXX`.

Enter the anonymous participant ID and select a compatible local model package, or use **pending mode** to inspect signal and motion status without numeric BP. Fitted models and calibration data are not bundled in this repository. Numeric BP remains subject to model eligibility and signal-quality checks; experimental overrides are described in the [operating reference](docs/operating_reference.md#experimental-pc-bp-viewer).

Close other collectors/viewers before connecting: only one program can own the device at a time. Use `tools/collect_ppg.py` when a recording must be saved. For an unflashed board, follow the [wiring and firmware instructions](docs/operating_reference.md#wiring) first.

## Working with VitalWard

| Task | Start here |
| --- | --- |
| Wire the sensors and build the firmware | [Operating reference](docs/operating_reference.md#wiring) |
| Record a trial and label cuff readings | [Collection protocol](docs/data_collection_protocol.md) |
| Review signals and heart rate | [Tool catalogue](tools/README.md#acquisition-and-trial-analysis) |
| Train and evaluate a model | [BP pipeline](docs/bp_pipeline.md) |
| Understand firmware timing and recovery | [FreeRTOS architecture](docs/rtos_architecture.md) |
| Run tests or contribute changes | [Development workflow](docs/development_workflow.md) |
| Find research guides and earlier results | [Documentation index](docs/README.md) |

Keep recordings, participant labels, fitted models and local hardware files backed up separately. Cloning the repository alone cannot reproduce a trained demonstration setup. The `participant-study-fw-v1.0` tag preserves the study firmware. Current firmware includes later clock-tracking and acquisition changes.
