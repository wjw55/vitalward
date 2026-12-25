# VitalWard course project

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

## Future work

- **Independent BP evaluation:** Freeze models and processing before collecting fresh, multi-day cuff-paired data with broader BP variation and an appropriate patient-study protocol. Compare against calibration-only predictions and evaluate calibration stability.
- **Consistent wearable hardware:** Improve sensor contact and optical clearance, reduce bulk with a custom circuit board, and evaluate the final assembly's signal quality, comfort and cleaning compatibility.
- **Live recovery and motion handling:** Measure end-to-end recovery during live use and investigate whether motion intensity and pulse quality can retain usable data while preserving accuracy.
- **Prolonged use and workflow:** Extend and measure battery endurance, then assess setup effort, staff interventions and potential hospital-dashboard integration in a future pilot.

[Back to the project overview](../../README.md)
