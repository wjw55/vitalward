# VitalWard V2 · reading and debugging the firmware

Start with the [baseline and design rationale](rtos_design.md). See the [validation report](rtos_validation.md) for which claims have test evidence. The easiest way to learn this system is to trace one sequence number, then deliberately lose one in the host fixture.

## 1. Walk through boot

```mermaid
flowchart TD
    A["app_main"] --> B["telemetry_init · USB and optional BLE"]
    B --> T{"Acquisition task created?"}
    T -->|No| D
    T -->|Yes| C{"Task initializes I²C and MAX"}
    C -->|No| D["Repeat startup fault every 5 s"]
    C -->|Yes| E["Probe and initialize optional ADXL"]
    E --> F{"GPIO ISR and PPG_RDY ready?"}
    F -->|No| D
    F -->|Yes| H["Emit headers and start pipeline"]
    H -->|Failed| D
    H -->|Ready| I["Service both FIFOs"]
    I --> J["Wait for INT or timeout"]
    J --> I
```

Open [main.c](../main/main.c). ESP-IDF already runs the scheduler when it calls app_main. Do not call vTaskStartScheduler. First telemetry_init installs or reuses USB Serial/JTAG and creates the BLE queues and status stream. It sets up NVS, NimBLE and GATT, starts the TX task, then starts the NimBLE host. This order prevents an active subscriber with no sender if TX task creation fails. A BLE initialization error permits USB collection if the USB driver is working. When both links fail, use the console or debugger.

i2c_master_init installs port 0 at 100 kHz. The MAX30102 at 0x57 must probe and initialize successfully. The ADXL345 at 0x53 is optional. Its absence produces PPG only, an initial warning and periodic motion reports marked imu_unavailable. Startup faults require intervention and restart. They repeat so that a late BLE subscriber can see them. There is no automatic sensor hot-plug detection.

After creating acquisition, app_main can return. Acquisition clears the cold power-on latch before configuring the MAX30102. It registers its own task handle with the falling-edge GPIO handler before enabling PPG_RDY, then reads back the sampling settings and interrupt enable. A mismatch or fresh PWR_RDY at final acknowledgement stops startup and repeats the fault. Acquisition emits the headers before pipeline_start creates the waiting consumer. The worker then owns all telemetry writes.

The ISR only signals acquisition with a task notification. Acquisition drains once at startup even if the line was already asserted. During streaming each subsequent wake reads MAX30102 status 1 before checking both FIFOs, including on FIFO reset retries. FIFO depth drives the number of reads. A notification during a drain stays pending even if reading FIFO data releases INT. A low pin without a notification triggers one immediate recheck, then a bounded wait prevents spinning on a stuck line.

### Recovery during acquisition

The [MAX30102 register descriptions, pages 12–14](https://www.analog.com/media/en/technical-documentation/data-sheets/max30102.pdf) explain two cases where reading a register clears evidence of a fault.

- Reading a complete FIFO sample clears the overflow counter. With N free slots, the first arrival can be immediate, but only arrival N+1 can be lost. Acquisition budgets 8 ms per interval, 20% shorter than the nominal 10 ms. At depths 31, 30 and 29 the first read must finish before 8, 16 and 24 ms respectively. Each completed safe read frees another slot. A long delay can still trigger a conservative reset. A confirmed hardware loss follows the existing overflow path. Otherwise `ppg_fifo_overflow_risk` reports an uncertain batch and `ovf` stays unchanged. A failed reset remains pending.
- During streaming, `ppg_power_ready` indicates configuration loss. A failed status read triggers full configuration verification. After each FIFO read, acquisition checks the PPG_RDY enable bit before publishing because a brownout clears it even if the power indication has disappeared. A mismatch produces `ppg_interrupt_config_lost`. A failed verification transaction discards the untrusted read and resets the FIFO. Empty FIFO observations spanning 100 ms trigger `ppg_stream_inactive` independently of the GPIO wakeup count.

On configuration loss or inactivity, acquisition resets the sensor, continues servicing the IMU during the 100 ms wait, then reapplies and verifies the boot settings. A failed attempt produces `ppg_power_recovery_failed` and retries after one second. No PPG data is accepted until recovery succeeds.

Both paths invalidate the PPG timestamp cursor and flag the first accepted PPG record for filter reset. They preserve the IMU cursor and both sequence counters. Check warning events alongside `timestamp_resyncs` because a discarded batch can leave the emitted sequence contiguous.

**Checkpoint** · Why emit headers before starting the worker? Why would passing a pointer to a local variable in app_main be unsafe even if startup always succeeds?

## 2. Follow PPG sequence 420

Suppose drain_ppg observes three samples at 4,220,000 µs. Assume this is the first batch after recovery and sequence 420 is next. The microsecond cursor starts at 4,200,000. The first sample might leave the device much later. That delay does not change its recorded time.

```mermaid
flowchart TD
    A["MAX FIFO · six bytes"] --> B["drain_ppg · seq 420, time 4200 ms"]
    B --> C["pipeline_ppg and post · copy record"]
    C --> D["processing_task and process_ppg"]
    D --> E["telemetry_ppg_sample"]
    D --> F["live_hr_process_sample"]
    F -->|Report due| G["telemetry_printf"]
    E --> U["USB row"]
    G --> U
    E --> Q["BLE sample queue"]
    G --> S["Status stream"]
    Q --> T["telemetry_tx_task"]
    S --> T
    T --> L["BleTelemetryDecoder.decode"]
    L --> P["Host line parsers"]
    U --> P
    P --> V["Viewer state and dashboard"]
```

1. [max30102.c](../main/max30102.c) reads the overflow counter and FIFO pointers. max30102_read_fifo_sample reads six bytes starting at register 0x07. Each three-byte value is masked to 18 bits. For example, red 80000 and IR 100000 are valid inputs.
2. [acquisition.c](../main/acquisition.c) owns both sequence generators and clocks. drain_ppg checks overflow before reading pointers. [ppg_clock.c](../main/ppg_clock.c) backdates the oldest sample. On later batches ppg_clock_observe makes one bounded phase adjustment per observation. The 1 ms minimum spacing is a monotonicity guard. A rejected observation increments the existing counter. A reset invalidates the cursor.
3. [pipeline.c](../main/pipeline.c) copies the sequence, reconstructed milliseconds, raw pair, filter-reset flag and enqueue time. Its post function never waits for space. The acquisition cursor and sequence advance on every trusted sample, including a record that fails to enqueue. The example's next values are 421 and 4210 ms.
4. [processing.c](../main/processing.c) runs process_ppg. It resets the live filter if flagged, calls telemetry_ppg_sample, then updates [live_hr.c](../main/live_hr.c) with IR, reconstructed time and the existing IR contact threshold. HR is a separate periodic status. For IMU, drain_imu reads signed axes via [adxl345.c](../main/adxl345.c). process_imu feeds [motion_status.c](../main/motion_status.c), which estimates gravity, maintains a 100-sample dynamic RMS window and applies warmup, hysteresis and dwell. The tracked threshold is 50 mg. A configured zero stays in calibration.
5. [telemetry.c](../main/telemetry.c) sends the USB line `420,4200,80000,100000` followed by a newline. A subscribed BLE client gets the numeric fields through a separate queue. build_ppg_packet starts each compact batch with an absolute sequence and time. Only consecutive sequences with 8–15 ms increments join that batch. A discontinuity starts another batch. Values that cannot fit use the existing absolute encoding. BLE carries 32-bit absolute sequence and millisecond fields, while the USB formatter accepts 64-bit fields. Plan for wrap on long runs.
6. [line_transport.py](../tools/line_transport.py) exposes SerialLineSource.readline and BleLineSource.readline. BleLineSource._notification uses BleTelemetryDecoder.decode to reconstruct line bytes. [collect_ppg.py](../tools/collect_ppg.py) parses rows with parse_ppg_row and parse_imu_row and separates comments via parse_firmware_status_line. New diagnostic comments are parseable. The existing metadata mapper only persists recognized fields, so retain the raw line log for V2 measurements.
7. [live_bp_presentation.py](../tools/live_bp_presentation.py) runs run_presentation_worker. LiveBPPresentationEngine.ingest calls [update_state_from_line](../tools/view_live_bp.py). A PPG sequence jump, non-increasing time or gap above 40 ms restarts the clean buffer. The engine publishes snapshots to [DashboardSessionController](../tools/view_live_bp_dashboard.py), which serves state and events. The embedded HR report is independent of host BP prediction. No BP model runs in either firmware task.

**Checkpoint** · If USB receives 420, 421, 422 and BLE receives 420, 422, where would you inspect first? If both streams jump but the acquisition sequence remains continuous in the debugger, which counters distinguish the two possible queue boundaries?

## 3. Scheduling and ownership

| Execution context | Priority | Stack | Owns | Sleeps or blocks on |
| --- | --- | --- | --- | --- |
| acquisition | idle + 4, unpinned | 6144 B | I²C, cursor state, drop counters, producer | PPG_RDY notification with a 20 ms recovery timeout |
| processing | idle + 2, core 1 | 6144 B | Consumer, HR, motion, CSV, telemetry enqueue | xMessageBufferReceive with portMAX_DELAY |
| ble_telemetry | idle + 1, core 1 | 4096 B | Pending packet, held samples, fragment sequence, queue reads | Idle delay or one-shot timer notification |
| NimBLE host | IDF configuration | IDF configuration | GAP/GATT events | nimble_port_run |
| esp_timer task | IDF configuration | Shared service | wake_sender callback | Timer service |

These values target the dual-core ESP32-S3. The worker uses float, so explicit affinity makes placement predictable under [IDF FreeRTOS FPU rules](https://docs.espressif.com/projects/esp-idf/en/v5.5.2/esp32s3/api-reference/system/freertos_idf.html). The integer acquisition path can run on either core. Core 1 still runs system work. Pinning does not reserve a CPU.

### Illustrative execution, with no measured durations

| Event | Acquisition | Processing | BLE |
| --- | --- | --- | --- |
| Both FIFOs accumulating | Waiting for INT or timeout | Waiting for a message | Waiting for a client or timer |
| Acquisition wakes | Acknowledges INT, reads depth and saves observation | Blocked | Can run if ready |
| First read succeeds | Posts a copy and proceeds to next read | Ready, may run concurrently on another core | Queued samples await pacing |
| Drains finish | Checks INT and pending notifications | Formats, filters, enqueues and blocks on empty | Can pack and send |
| BLE notification fails | Continues acquisition | Continues until transport queues fill | Holds packet for retry |
| Worker stalls | Continues acquisition, starts counting drops if necessary | Input backlog grows | May drain existing backlog unless starved |
| Worker resumes | Next accepted record carries reset flag after loss | Processes retained records, resets affected filter at gap | Sends new independent batches |

The 20 ms timeout spans two ticks at 100 Hz. Tick alignment, scheduling and I²C service time affect the actual gap. The existing `max_poll_gap_us` field measures the largest gap between service starts. The separate `# acquisition_stats` comment counts notification wakes, timeout wakes, low-level rechecks and extra notifications collapsed into a wake. The initial drain contributes to none of these counters. See the [wiring and validation procedure](operating_reference.md#wiring).

### What keeps this safe

- The [pipeline API](../main/pipeline.h) has one producer and one consumer. The message buffer supplies record boundaries and the consumer wakeup. A second sender would violate the contract. Do not reuse the consumer's default task notification for an unrelated ISR.
- A sample uses only the prefix through the sample union member. Short text includes its terminating zero. Health contains a copy of acquisition_state_t and producer counters. [diagnostics_report](../main/diagnostics.c) never reads live driver globals. This prevents torn 64-bit reads on a 32-bit MCU.
- Of 8192 payload bytes, normal samples leave 1024 for diagnostics. Warnings leave space for a health snapshot. Health itself can fail if the worker never drains. Cumulative drops appear in a later snapshot. The rough empty-buffer raw capacity in seconds is `floor(7168 / sample_bytes) / 200` at nominal combined rate. Use the device's reported sample_bytes because host alignment and the length prefix can differ. More buffering increases maximum stale latency.
- A dropped sample sets a sticky reset for that sensor. The first subsequently accepted sample carries it. Already queued samples still belong to the earlier segment. A flag on the record is essential because immediately changing the worker's filter from acquisition would reset it out of order. FIFO overflow uses the same boundary.
- The BLE status stream has one writer after startup. Sender state and GAP changes share short telemetry_lock critical sections. No driver call, queue wait, allocation or notification send belongs inside the lock. A disconnect, unsubscribe or host reset increments session. New writes are gated until TX finishes any old write and drains queued, held and pending state. posted_us also rejects processing backlog predating subscription. Session purges count separately from enqueue failures. An accepted notification still does not prove reception.
- A one-shot esp_timer calls wake_sender to notify only the TX task. Nominal delays are 7 ms below MTU 64 and 30 ms above or at 64. With a 100 Hz tick, a 7 ms tick conversion yields zero. A failed timer falls back to a delay of at least one tick and increments pacing_errors. TX offers a status fragment after four raw packets. At MTU 23 the theoretical capacity is two normal samples per packet. At 7 ms with four of five packets carrying samples, the ideal ceiling is about 229 samples/s before retries or scheduling costs. Compare that small margin with 200 samples/s combined. Validate it on Windows.
- Only the MAX30102 signals acquisition. Independent IMU sample timing still comes from the ADXL FIFO and its clock cursor.

**Checkpoint** · How could a higher processing priority increase BLE drops? Why is an overflow reset flag attached to the next accepted sample safer than clearing the filter immediately?

## 4. Debugging from a Windows ESP-IDF terminal

Use a clean feature checkout and ESP-IDF v5.5.2. Inspect git status first. The commands below use a separate build configuration and never flash the board.

```powershell
git status --short --branch
idf.py --version
idf.py -B build_v2 -DIDF_TARGET=esp32s3 -DSDKCONFIG="$PWD/build_v2/sdkconfig" build
idf.py -B build_v2 size
python -m unittest discover -s tools/tests -p "test_*.py" -v
node tools/tests/test_dashboard_canvas.cjs
```

Use the existing VS Code workspace. For a board already running the matching image, use a matching ELF and an attach-only debug configuration. Check launch settings for automatic flash or reset steps before attaching. Close any competing serial monitor or collector. Start with the task list, call stacks and the following counters. A breakpoint can itself overflow a FIFO while the external sensor keeps running. For timing measurements prefer short GPIO markers and an external logic analyzer such as the AD3. Record SCL and SDA transactions alongside the markers. Do not infer optical sampling time from bus traffic alone.

| Symptom | First comparison | Where to stop or what to measure |
| --- | --- | --- |
| Missing samples | Match sequence numbers across USB and BLE. Compare ovf, fifo_overflows, i2c_errors, ppg_drops, imu_drops, usb_drops and dropped_records | drain_ppg, drain_imu, post and the BLE builder. A failed hardware read may leave no sequence gap |
| Queue growth | Falling min_free_bytes plus rising max_wait_us points to processing. Rising queued_ppg or queued_imu alone points to TX | Inspect processing_task and telemetry_tx_task. Check negotiated MTU, notification errors and pacing_errors before resizing |
| Starvation | Check whether a ready task actually runs. Compare max_poll_gap_us with max_service_us | Use a short scheduler trace or optional FreeRTOS runtime stats build. A worker that never blocks can starve TX. A blocked worker waiting on an empty input is healthy |
| Stack corruption | Track acq_stack, proc_stack, ble_stack and min_heap under sustained faults | IDF high-water values are minimum unused bytes. Initial zero TX reading can mean no measurement yet. Enable stack overflow checking in a diagnostic build and decode panic backtraces with the matching ELF |
| Suspected deadlock | Capture both cores' backtraces and identify the expected wakeup for each blocked task | A waiting worker needs producer progress. A waiting sender needs its timer. Check for new locks around I/O or a second stream writer |
| Priority inversion | Look for a high-priority task blocked on a resource owned by a low-priority task while medium-priority work runs | No application mutex currently guards I²C. Check driver waits and critical-section lengths. If another bus client is added, route it through the owner or bound a priority-inheriting mutex around a complete operation |
| Timing anomaly | Compare poll gap, service time, FIFO depth, clock_phase_error_us, clock_rejected_observations and host receipt gaps | The first two are lifetime maxima. Service ends before the periodic health report. They are not a jitter histogram. Measure per-loop timestamps externally for percentiles |
| Reconnect trouble | Check session_flushes, subscribed, mtu, queued_bytes and notify_errors | Inspect telemetry_gap_event, begin_ble_write and the TX epoch check. Host collection should stop on disconnect. Viewer reconnection starts a fresh window |

Continuous silence is itself a failure signal. Monitoring shares the output path, so a hung task cannot reliably report its own failure. A zero drop counter cannot prove end-to-end delivery. Capture complete raw comments alongside decoded rows.

**Checkpoint** · If max_service_us stays low while max_poll_gap_us rises, which tasks or waits do you examine next? How would you distinguish a broken sensor clock from a delayed host read?

## 5. Extend it safely

Read the [host harness](../tools/tests/firmware/test_pipeline.c) and [test expectations](../tools/tests/test_firmware_pipeline.py). Run the pressure case and predict which sequence will resume. Change the stall length in a disposable test branch, observe when the first drop appears and relate that threshold to actual record size. Then compare the same counters on hardware. For a new sensor on I²C0, first calculate its worst-case blocking time and remaining FIFO margin. For expensive signal processing, measure actual worker occupancy before adding another queue and task.
