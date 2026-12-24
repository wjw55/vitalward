# FreeRTOS validation and engineering review

## PPG_RDY hardware follow-up · deferred

For the software review of `feature/ppg-ready-acquisition`, track the INT wire
and physical validation separately. The proposed input remains GPIO1 (XIAO D0).
**Hardware validation is pending.** The earlier bench results below predate
interrupt-driven acquisition. Keep the existing flashed firmware in place
until a separate bench session.

The host test `test_unwired_recovers_both_fifos_without_claiming_interrupts`
exercises the bounded timeout with INT disconnected. In a separate ten-minute
simulation of firmware commit `8331520`, the unwired run delivered all 59,811
scripted PPG samples and 60,982 IMU samples with zero interrupt wakeups.
A second simulation injected a silent sensor reset. PPG resumed after one
reinitialization and the IMU sample count stayed at 60,982.

### Bench checklist

- [ ] Confirm D0 is free and verify the breakout's INT pull-up and idle voltage.
- [ ] Run the [unwired control and connected checks](operating_reference.md#wiring)
      with power off for wiring changes. Record the firmware commit and actual pin.
- [ ] Save the INT edge trace and changes in `interrupt_wakeups`, `timeout_wakeups`
      and `level_rechecks`. Confirm that interrupts drive acquisition when wired.
- [ ] Compare PPG and IMU rates, sequence gaps, FIFO resets, clock errors and
      transport drops in both runs. Record the results here before claiming
      physical interrupt validation.

## Earlier FreeRTOS decision

19 December 2026 · ESP32-S3 · feature/freertos-architecture

The V2 bench results support merging for the tested personal-project workload once a clean feature build confirms the tracked configuration. The original CI review had no board access. The subsequent Windows bench runs below cover the feature worktree at 68fa951 with local configuration changes. The summaries do not identify the flashed binary by hash or include a paired main run.

## Windows bench results, 19 December 2026

XIAO ESP32-S3, MAX30102 and ADXL345. Results come from operator-supplied host reports. Keep NimBLE logging at WARNING for new builds. Check existing sdkconfig explicitly because previously generated settings can persist. The feature CI build checks the resolved setting.

| Trial | Observed result |
|---|---|
| MTU 23 logging comparison | The earlier 90 s run recorded 326 additional BLE queue drops. After reducing logging, 18,135 overlapping rows matched and there were no sequence gaps. Mean notification throughput rose from 116.43 to 132.71/s. |
| 30 min USB and BLE, MTU 23 | 179,421 PPG and 182,947 IMU records matched at 99.68 and 101.64 Hz respectively. Zero sequence gaps on either link. 360 RTOS reports per link. Maximum reported poll gap 10.733 ms and message wait 569 µs. Minimum free stack in bytes was 4,200 acquisition, 3,080 processing and 2,120 BLE. Minimum free heap was 192,844 bytes. |
| Orderly BLE reconnection | Six sessions, five reconnections and six flushes. All 18,123 BLE records matched USB. Continuous USB acquisition over 211.48 s. |
| USB reader paused 30 s with port open | BLE delivered 7,974 PPG and 8,133 IMU rows without discontinuities in 80 s. USB missed 2,622 PPG and 2,676 IMU rows. Failed USB writes rose from 97,475 to 102,850 and stayed flat during recovery. After a 10 s drain window all 4,028 USB rows matched BLE in the 20 s recovery window. |

Failed writes count incomplete or rejected writes, including diagnostics. Sensor gaps count missing records. The reports cannot attribute the 77-count difference to specific lines. USB loss during a stalled reader is intentional. Data collection requiring complete records should reject gaps.

The remaining procedures below are follow-up coverage. Abrupt radio loss, forced processing stalls, sensor fault injection and multi-hour endurance remain unverified. These results establish transport behaviour only and make no claim about physiological accuracy.

## Reproducible evidence

The baseline firmware and host code in [run 50232666221](https://github.com/wjw55/vitalward/actions/runs/50232666221) match d7ead0b. The only additions at that point were the design and CI workflow. [First task split](https://github.com/wjw55/vitalward/actions/runs/50232854555) and [transport and host fixture](https://github.com/wjw55/vitalward/actions/runs/50233190657) were also built separately. [Reviewed firmware b77ced7](https://github.com/wjw55/vitalward/actions/runs/50233353881) includes partial-reset recovery. See the [workflow](../.github/workflows/freertos.yml) for commands and the [developer guide](rtos_architecture.md) for isolated builds.

Both builds passed with ESP-IDF v5.5.2 in the Espressif container, IDF_TARGET=esp32s3, CONFIG_FREERTOS_HZ=100 and CONFIG_MOTION_THRESHOLD_MG=50. The reviewed build completed 1198 Ninja steps with no compiler warnings or errors in the log. CI prints flashing instructions as part of the build output. It never runs them.

| idf.py size | Baseline | Reviewed | Change |
| --- | ---: | ---: | ---: |
| Total image, bytes before padding | 478,933 | 480,869 | +1,936 |
| Linked DIRAM, bytes | 101,947 | 102,915 | +968 |
| .bss within DIRAM, bytes | 7,352 | 8,192 | +840 |

The linked RAM change excludes new runtime allocations. Reserve about 20 KiB for two 6144-byte stack requests and an 8192-byte buffer, plus control structures, timer and allocation overhead. The IDF main task normally exits. Measure the actual net heap cost on target.

| Build | SHA-256 of ppg_logger.bin |
| --- | --- |
| Baseline CI | `49b7263bce898712e2c8008f398cc980f139f7a216772af72da92fe33a3ea247` |
| Reviewed CI | `6e4b878783a6db130baa79383e48231e00b04fafb55af554a74e466a41e03de5` |

These identify the CI outputs only. A fresh build can embed different metadata.

| Run | Discovered | Passed | Skipped | Failures | Errors |
| --- | ---: | ---: | ---: | ---: | ---: |
| GitHub Linux baseline | 371 | 369 | 2 | 0 | 0 |
| GitHub Linux reviewed firmware | 376 | 374 | 2 | 0 | 0 |
| Workspace Linux baseline | 353 | 348 | 2 | 1 | 2 |
| Workspace Linux reviewed firmware | 358 | 353 | 2 | 1 | 2 |

- Both CI runs passed the five additional Node canvas checks. The two unittest skips require local participant fixtures and a graphical desktop. The CLI error printed by the output-directory collision test is expected. CI used Python 3.12, NumPy 2.5.5, SciPy 1.18.1, pandas 3.1.2, Flask 3.1.3 and pyserial 3.5. Dependencies are not fully locked, so capture versions on reruns.
- The workspace has GCC 14.2, Python 3.12.16, NumPy 2.3.5 and SciPy 1.17.0. No local idf.py or serial device was available. Package installation could not resolve pyserial. Missing Flask prevents dashboard test discovery and missing pyserial breaks the silent-serial mock. The flat IR subcase in test_contact_clipping_and_inconsistent_waveform_rejected was unexpectedly usable on both local revisions. It passed on both CI runs. The causal dependency or platform difference is unresolved. Investigate separately before using that precheck for data acceptance. No BP source or test expectation was edited.
- The existing test_ppg_clock.c ran via unittest. It exercises ±25 µs nominal-period deviations, one- and four-entry batches over 60,000 samples, phase limits, monotonicity, invalid depths and resync. Existing transport tests exercise the Python decoder, fragmentation and disconnect behaviour. They do not execute the radio stack.
- The five new host cases compile the actual C acquisition, message producer/consumer, diagnostics, processing, clock, HR and motion code with warnings as errors. They also passed a separate GCC AddressSanitizer and UndefinedBehaviorSanitizer run. LeakSanitizer cannot operate under the workspace tracer, so that check was disabled. No heap leak claim follows.
- Git diff checks passed. No production Python file, BP configuration, data, model package, BLE UUID, CSV schema or clock algorithm changed. Existing packet builders were retained. Actual USB driver output and over-air byte equality need board measurements.

### Host fault injection

The interrupt-driven tests compile the production MAX30102 driver against a simulated I²C register bus. They inject overflow after a 31-entry pointer snapshot, loss during a pop that clears the counter, and a failed final FIFO reset write. Safe batches of 31, 30 and 29 samples exercise the previous false reset boundaries. Power-reset cases cover startup before enable and at final acknowledgement, resets between pointer and data reads, loss of the latch during a batch, silent inactivity, failed re-enable and a failed acknowledgement. Assertions check restored settings, fresh timestamps, the HR filter restart, continuous IMU service and resumed interrupt wakes. These scenarios still require physical validation.

[Fixture](../tools/tests/firmware/test_pipeline.c) substitutes a virtual clock, task creation, cooperative execution, bounded byte storage, sensor transactions and transport sinks. [Assertions](../tools/tests/test_firmware_pipeline.py) use the existing Python parsers. Each process first forces buffer and worker-creation failure, then starts normally. This exercises application policy. It does not simulate SMP, real transaction latency, a radio, USB blocking or the FreeRTOS kernel.

| Scenario, 510 virtual service passes | Observed result |
| --- | --- |
| Healthy, first PPG batch of three | 512 PPG and 510 IMU rows. First PPG times 980, 990, 1000 ms. Exact 10 ms virtual spacing and zero input drops |
| Hold consumer for 3 virtual seconds | Producer still read 512 and 510. Delivered 283 and 280. Counted 229 PPG and 230 IMU drops. Each gap matched its counter, both resumed through the last sequence, no status drops. First motion report after the gap was calibrating |
| Overflow and I²C faults | 508 and 509 rows. Three injected PPG I²C failures, overflow count 3, one IMU overflow. First resynchronized rows at 1030 ms |
| First reset attempt fails on both devices | Both reset operations retried before draining. IMU resumed at 1040 ms. The failed PPG read at 1050 ms triggered another reset and PPG resumed at 1060 ms |
| No IMU | 512 PPG rows, no IMU rows, explicit imu_unavailable reports |

The fixture uses a 48-byte sample including host length overhead. Its worker is re-entered on each drain, so worker-local timing maxima and dummy stack/heap readings are meaningless here. Neither the virtual rate nor the precise drop counts predict board performance.

## Engineering review

| Severity | Finding | Disposition and residual risk |
| --- | --- | --- |
| High | Partial MAX reset can clear its own overflow flag. Partial ADXL reset can leave bypass selected | Pending state survives failed writes. Retry before reading new entries and reset the affected filter in order. Covered by fault injection |
| High | BLE allocation failure could make statistics dereference missing buffers | Release partial buffers and guard all queries. Start TX before the host. Confirm actual low-heap behaviour on target |
| High | A sleeping sender can miss a rapid disconnect and reuse held or pending data | Session counter, writer gate, pre-subscription cutoff, queue purge and final link check. A disconnect may still race an in-flight NimBLE call. Stress handle reuse on hardware |
| High | Worker overload could hide loss or combine unrelated filter history | Whole-record zero-wait drop, cumulative counters, original sequence and sticky filter reset. Host stall test passes |
| Medium | A 7 ms BLE delay became zero ticks at 100 Hz. Intermediate MTUs have lower capacity than MTU 247 | One-shot timer notification, minimum one-tick fallback, short pacing below 64, more status opportunities. New pacing may change throughput, airtime and power |
| Medium | USB writes were unchecked. Truncated status could concatenate records | Count unsuccessful writes, increase status capacity, discard oversized diagnostics and count format errors. Test unread USB and both links together |
| Medium | A delayed or hung worker can delay both outputs and health | Acquisition remains isolated. A stalled output cannot report itself reliably. Use independent host silence checks and watchdog evidence |
| Medium | One failed device can still delay its bus peer | Keep bounded driver waits. Test stacked timeouts. No bus recovery, hot-plug support or hard real-time bound was added |
| Low | Older Actions runtimes reported Node deprecation | Upgraded checkout and setup-python to v6. Validate dependencies again on future runs |

No unresolved critical defect was identified in this review. The original software review left link, scheduling and memory risks for bench testing. The existing NVS initialization can erase NVS on incompatible or exhausted pages. Review device provisioning and backups before authorizing any hardware deployment.

## Board validation still required

Use the same XIAO, power source, wiring, host, sensor configuration and negotiated MTU for both revisions. Build each from a clean configuration. Record Git SHA, ESP-IDF version, sdkconfig, ELF and binary hashes, boot identity, raw status and row logs with monotonic host receipt times. Use distinct ignored directories. Obtain authorization before any flash. Capture from one reader per interface. Do not run a serial monitor and collector on the same port.

| Exercise | Procedure and evidence to keep |
| --- | --- |
| USB only | 90 s with BLE unsubscribed, then 5 min for clock comparison. Verify headers, both rates, gaps, phase residuals and exact counter deltas |
| BLE only | 90 s on battery at MTU 23 and a larger negotiated MTU. Log queue depth, status freshness, retry counts and sequence continuity. Unread USB drops are expected |
| Both links | Capture 90 s concurrently. Join by stream and sequence. Compare timestamp and every raw field, report unmatched rows outside startup and shutdown windows |
| Interrupt communications | Stop reading USB for 30 s while BLE continues. Resume and check USB loss accounting. Disconnect, rapidly reconnect and toggle subscriptions. Verify no prior-session backlog. Collector must stop and viewer must rebuild its clean buffer |
| Sustained run | 30 min minimum BLE run, then multi-hour dual run. Trend stack minima, minimum heap, task CPU time if enabled, FIFO occupancy, poll gap, service and queue delay. Check for resets and drift |
| Load and queue pressure | On a disposable diagnostic build, delay only the worker for 100 ms and then 2 s. Repeat with TX alone delayed. Check independent counters, worker filter recovery and zero unexpected sensor faults. Do not halt both CPUs to model a single stalled task |
| Sensor faults | With power off, test startup without each sensor separately. Use a controlled test double or fault injector for NACKs, failed reset writes and FIFO saturation. Verify warnings, retry, resync and PPG-only fallback |
| Timing | Record FIFO observations, GPIO markers, SCL/SDA and independent data-ready edges where available. Compute distributions of wake intervals and service times. Compare both clock residuals and host receipt intervals |

Calculate effective delivered rate as (received rows − 1) divided by elapsed seconds, using sensor time and host time separately. Count missing sequences as the sum of positive jumps minus one per jump, splitting sessions at resets. Check duplicates and reversals separately. Compute completeness from rows divided by expected sequence span and compare counts to wall time. Continuous sequences alone miss hardware loss. Report p50, p95, p99 and maximum timing gaps from actual per-event traces. Lifetime maxima cannot recover those percentiles.

Use the [existing BLE acceptance criteria](ble_transport.md) for healthy active links. Target approximately 100 Hz per stream, at least 99.5% completeness, identical overlapping rows, zero FIFO, I²C and BLE queue loss. Also require zero new input drops and no active USB write losses. For injected faults expect specifically attributable losses and successful recovery. Compare the paired runs directly. The [historical corrected five-minute bench](ppg_timestamp_tracking.md) reported zero sequence gaps, clock rejections, overflows and I²C errors, and 11 ms maximum PPG interval. That older measurement is a reference only. CPU use, jitter distributions and power remain unmeasured.

**Learning points**

- A FIFO can lose samples before sequence IDs are assigned. Check effective rate and overflow counters alongside continuity.
- A stalled USB reader can cause nonblocking writes to fail while BLE continues delivering samples.
- A partial MAX reset can clear the overflow counter before later pointer writes fail. Keep recovery pending until the full reset succeeds.
- Compare the first BLE sequence against concurrent USB after reconnect. Old BLE rows while USB stays current suggest replay. Delays on both links warrant checking processing wait and input drops.
