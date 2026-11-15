# VitalWard

**A cuff-calibrated upper-arm blood-pressure research prototype.**

VitalWard explores whether an optical pulse sensor and motion sensing can support more frequent blood-pressure (BP) estimates between routine cuff checks. Built for NUS CDE3301 with input from Alexandra Hospital (AH), it combines a wearable band, wireless acquisition, laptop-based processing and a local dashboard.

**Status:** Course project completed; development paused. This repository preserves the final software baseline and supporting experiments. BP estimation remains experimental and is not intended for clinical decisions or to replace routine cuff measurements.

## Prototype

![VitalWard local dashboard beside the assembled upper-arm prototype with a black housing and blue strap](docs/images/vitalward-prototype-dashboard.png)

*Actual prototype and dashboard. The screenshot shows the opt-in experimental 30-second mode and a held estimate labelled “Last validated”; that interface label does not establish clinical validation or a fresh measurement.*

The final wearable integrates a MAX30102 optical pulse sensor, an ADXL345 accelerometer, a Seeed Studio XIAO ESP32-S3 and a rechargeable battery in a layered 3D-printed housing. A laptop receives the signals and performs BP estimation; the band does not calculate BP itself.

## Final capabilities

- **Signal acquisition:** Timestamped red/infrared pulse signals and three-axis acceleration, both configured nominally at 100 Hz, streamed over USB serial or Bluetooth Low Energy (BLE).
- **Personalised estimation:** An initial cuff reading paired with pulse-wave features provides calibration. Models estimate subsequent systolic and diastolic BP changes relative to that reference.
- **Quality checks and recovery:** Motion, contact, waveform quality, timing and sensor-health checks gate new estimates. Movement clears the usable buffer; estimation is reassessed automatically as fresh stationary data accumulate.
- **Local dashboard:** Displays the pulse waveform, motion, signal quality, estimate age and session history. A previous accepted estimate may be shown with its age during recovery. The dashboard is display-only and does not save recordings.
- **Offline evaluation:** Separate tools retain recordings, review signal/heart-rate quality, compare BP models and reproduce feasibility and recovery experiments.

The standard live policy requires 85 seconds of continuous stationary data. The opt-in 30-second policy and motion-informed offline research remain experimental; new live BP estimates are not produced during detected movement.

## Results and limitations

The following results are summarised from the team's *CDE3301 Design Report, AY 2026/2027*. Tests used different prototype configurations and evaluation procedures; results from earlier assemblies do not establish the final housing's accuracy.

| Evaluation | Reported outcome | Scope |
| --- | --- | --- |
| Upper-arm heart rate | Mean absolute error (MAE) **2.49 BPM**; **6/7 trials** accepted | Historical offline estimator; errors describe accepted trials against subsequent Omron pulse readings. |
| AH signal usability | **34/36 recordings (94.4%)** accepted from **12 staff volunteers** | Separate feasibility policy; the stricter policy accepted 9/36. Acceptance is not BP accuracy. |
| Historical personal BP | Systolic/diastolic MAE **3.48/1.83 mmHg**, versus **7.00/2.20** for calibration-only predictions | One participant, five chronological test occasions; previously examined development evidence. |
| AH BP feasibility | Participant-balanced systolic/diastolic MAE **6.60/4.09 mmHg**, versus **5.50/4.75** for calibration-only predictions | Participant-held-out evaluation across 12 staff and 22 follow-ups. Only diastolic BP improved on calibration-only predictions. |
| BLE acquisition | **30 minutes** without detected sample-sequence loss | USB-powered stationary bench test; battery endurance, wireless range and prolonged on-body reliability were not established. |
| Post-motion recovery | **30.18–33.55 seconds** after recorded stillness across **six movement bouts** | Offline replay from one participant using the experimental 30-second policy; no recovery BP references or live dashboard latency measurements. |

These findings support technical feasibility, with mixed BP-model performance. The historical short-window comparison retained 71.2% of standard-policy updates, below its 80% target; the later recovery recordings provided only two standard-policy updates for comparison. Faster recovery therefore does not establish equivalent availability or accuracy.

Clinical accuracy, calibration stability over multiple days, final-assembly performance, prolonged comfort and cleaning compatibility remain unestablished. The report notes approximately five hours of observed battery runtime; systematic endurance testing remains outstanding.

## Quick start

For a demonstration, use the browser dashboard. Run the following from this repository's root with Python available:

```powershell
python -m pip install numpy pandas scipy matplotlib scikit-learn pyserial joblib -r requirements-dashboard.txt -r requirements-ble.txt
python tools/view_live_bp_dashboard.py
```

The dashboard opens at <http://127.0.0.1:8765>. Power the prototype, choose USB serial or BLE, and select the device. For BLE, the device advertises as `PPG-LOGGER-XXXXXX`.

Enter the anonymous participant ID and select a compatible local model package, or use **pending mode** to inspect signal and motion status without numeric BP. Fitted models and calibration data are not bundled in this repository. Numeric BP remains subject to model eligibility and signal-quality checks; experimental overrides are described in the [operating reference](docs/operating_reference.md#experimental-pc-bp-viewer).

Close other collectors/viewers before connecting: only one program can own the device at a time. Use `tools/collect_ppg.py` when a recording must be saved. For an unflashed board, follow the [wiring and firmware instructions](docs/operating_reference.md#wiring) first.

## Documentation

| Guide | Contents |
| --- | --- |
| [Operating reference](docs/operating_reference.md) | Wiring, firmware build/flash, detailed commands, viewers and experimental options |
| [Collection protocol](docs/data_collection_protocol.md) | Mounting, trial recording and cuff-reference labelling |
| [BP pipeline](docs/bp_pipeline.md) | Feature extraction, calibration, evaluation and model-package requirements |
| [BLE transport](docs/ble_transport.md) | Wireless protocol and hardware validation procedures |
| [Tool catalogue](tools/README.md) | Primary commands, fallback viewers, shared modules and tests |
| [Documentation index](docs/README.md) | Optional research, processing details and historical reports |
| [Development workflow](docs/development_workflow.md) | Branches, regression checks and local-file handling |

Participant recordings, labels, fitted models, generated results and local hardware files are excluded from Git. Preserve them separately when archiving the project; cloning this repository alone will not reproduce a trained demonstration setup. The `participant-study-fw-v1.0` tag preserves the participant-study firmware; current `main` includes later clock-tracking and collection changes.

## Future work

- **Independent BP evaluation:** Freeze models and processing before collecting fresh, multi-day cuff-paired data with broader BP variation and an appropriate patient-study protocol. Compare against calibration-only predictions and evaluate calibration stability.
- **Consistent wearable hardware:** Improve sensor contact and optical clearance, reduce bulk with a custom circuit board, and evaluate the final assembly's signal quality, comfort and cleaning compatibility.
- **Live recovery and motion handling:** Measure end-to-end recovery during live use and investigate whether motion intensity and pulse quality can retain usable data while preserving accuracy.
- **Prolonged use and workflow:** Extend and measure battery endurance, then assess setup effort, staff interventions and potential hospital-dashboard integration in a future pilot.
