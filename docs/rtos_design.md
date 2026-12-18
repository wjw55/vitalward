# VitalWard V2 · architecture review and design

## Evidence and scope

The reference is main at d7ead0bb36fc5de468004dd9b4e65c566b73b9cc. All 133 tracked files and the Git tree matched that commit. This workspace did not include the Windows checkout, ignored sdkconfig, recordings, local refs or uncommitted work. The remote listed only main. [Development workflow](development_workflow.md) identifies a separate rtos-trial experiment. Neither its contents nor its correctness can be inferred from that note. Compare it separately if recovered. No experiment code is assumed here.

## Before the change

```mermaid
flowchart TD
    A["ESP-IDF main task · app_main"] --> B["telemetry_init · USB, NVS, NimBLE"]
    B --> H["NimBLE host · GAP callbacks"]
    B --> C["I²C0 · probe MAX then optional ADXL"]
    C --> D["Poll PPG then IMU · reconstruct time"]
    D --> E["Format rows, HR, motion and statistics"]
    E --> U["USB serial JTAG · zero wait"]
    E --> Q["Two sample queues and a status stream"]
    Q --> T["ble_telemetry · core 1"]
    H --> T
    E --> F["Relative 10 ms delay"]
    F --> D
```

In main/main.c the IDF main task never returns on a normal boot. Both drivers use I²C0 on GPIO5/6 at 100 kHz. The MAX probe is mandatory. Its initialization resets the chip, waits 100 ms and verifies the part ID. The optional IMU starts in standby and waits 20 ms after entering measure mode. The first headers advertise the available streams. Missing IMU produces periodic unavailable reports. The original MAX probe could return with only a driver log. Some initialization failures abort via ESP_ERROR_CHECK.

Each iteration checks the MAX overflow counter before subtracting the five-bit FIFO pointers modulo 32. A reported overflow skips draining, clears the FIFO and invalidates the cursor. Zero pointer difference alone cannot distinguish full from empty. On a good batch, the observation precedes the data reads. The ADXL stream FIFO is treated as suspect at 32 entries and reset via bypass. Each successful six-byte read advances its own acquisition sequence. Failed reads break that drain. A hardware reset can lose samples with *continuous* sequence numbers. Check counters and elapsed time too.

Each I²C transaction can wait up to its requested 50 ms timeout plus scheduling overhead. Multiple transactions can accumulate. With each sensor nominally producing 100 samples/s, 32 samples represent about 320 ms from empty. Ten entries already waiting leave only about 220 ms of nominal space. The task also performs filtering, string formatting, direct zero-timeout USB writes, BLE enqueue attempts, one-second reports and five-second statistics before sleeping. Its period includes all that work. The sensor oscillators determine sample rate.

Existing FreeRTOS isolation is substantial. NimBLE runs its own host loop. The 4096-byte, priority 1 sender batches up to 15 samples, alternating streams and periodically servicing status. Enqueue uses zero wait. Two queues hold 256 samples each, approximately 2.56 seconds per stream at nominal rate. A 16 KiB single-writer, single-reader stream carries fragmented status. A short portMUX critical section protects link state and counters. The USB TX buffer requests 8192 bytes. Read [BLE transport](ble_transport.md) and [clock evidence](ppg_timestamp_tracking.md) for the wire format and historical measurements.

The baseline ignores USB write results. A partial BLE allocation leaves null handles exposed to the statistics path. A 7 ms delay can truncate to zero ticks. A fast disconnect and reconnect while TX sleeps can hide a session transition and keep stale pending bytes. Adding a second status writer would violate the stream buffer contract. Splitting I²C by sensor would require extra serialization around observations and resets.

**Review questions**

- Why can the ADXL FIFO overflow while the PPG sequence remains contiguous?
- Which costs still occur in the original main task when the BLE client disappears?

## Proposed responsibilities

| Task | Priority above idle | Stack in bytes | Core | Owns and waits for |
| --- | ---: | ---: | --- | --- |
| IDF main | IDF default | IDF configuration | IDF configuration | Startup only, then return |
| acquisition | 4 | 6144 | unpinned | Both drivers, clocks, counters and polling. Bounded I²C waits and a relative delay |
| processing | 2 | 6144 | 1 | Input buffer, live filters, USB and BLE enqueue. Block on a complete message |
| ble_telemetry | 1 | 4096 | 1 | Packing, pacing, pending retries and old-session cleanup |
| NimBLE host | IDF configuration | IDF configuration | IDF configuration | GAP and GATT, waiting inside nimble_port_run |

```mermaid
flowchart TD
    X["MAX30102 FIFO"] --> A["acquisition"]
    Y["ADXL345 FIFO"] --> A
    A -->|"timestamped records and diagnostics"| M["8 KiB message buffer"]
    M --> P["processing"]
    P --> F["HR and motion state"]
    F --> P
    P --> U["USB · CSV and comments"]
    P --> Q["PPG and IMU queues · status stream"]
    Q --> T["BLE TX"]
    T --> N["NimBLE notifications"]
    U --> L["Python line source"]
    N --> L
```

**Why this split.** One bus owner preserves transaction ordering. No other client needs the bus, so a mutex adds no protection. A second acquisition task would still queue behind a failed transfer. One downstream worker removes per-sample floating point, CSV formatting and transport calls from that path. Keeping the filters and USB together limits memory and wakeups. It also means sustained downstream stalls can affect both outputs. BLE retains its own retry path. Monitoring rides on the five-second cadence. A dedicated monitor could detect a hung producer independently, but the initial design relies on host silence detection and watchdogs for that case.

**Scheduling.** Priorities are starting values, below critical system work. The integer acquisition code can run on either core. Explicit placement for the floating-point worker avoids accidental affinity on first FPU use. The worker must block when empty so the sender gets CPU time. Keep relative polling to match the baseline and avoid catch-up loops after a bus stall. Verify actual tick rate. A watermark interrupt could reduce empty polls and narrow observation uncertainty. It needs confirmed wiring, interrupt clear semantics, a timeout fallback and new phase tests. Defer it. A notification is a good wakeup for a timer or ISR, but cannot hold variable payloads or replace sample ordering.

**Buffer and memory.** Use a single-producer, single-consumer FreeRTOS message buffer. It preserves complete variable-sized records with a length prefix. A fixed queue sized for the longest diagnostic would waste most of its space on samples. A raw byte ring would need explicit record framing. One writer and one reader remove the need for a semaphore or shared pointer pool. Use checked startup allocation, with no per-sample application allocation. Static allocation could reserve predictable RAM at link time. Dynamic creation matches the existing telemetry path but competes with NimBLE for contiguous memory. Budget 20 KiB for the two stacks and new payload buffer plus task control blocks, buffer bookkeeping and alignment. Measure free heap and minimum stack margin before shrinking. Existing transport storage and driver/host allocations are additional.

**Time.** A task wake is permission to inspect a FIFO. An observation at t with n entries estimates the oldest sample at t − (n − 1) × 10 ms. The PPG cursor follows one sixteenth of the phase error, capped at ±250 µs, rejecting magnitude above 40 ms and enforcing at least 1 ms spacing. ADXL follows one eighth capped at ±1 ms. Draining advances each cursor on successful reads. Neither the processing wake nor the PC receipt time enters that calculation.

**Failure contract.** Stop acquisition visibly if the bus or required sensor fails startup. Degrade to PPG only for a missing IMU. Keep FIFO resets and I²C warnings. Never renumber a captured sample after a failed enqueue. Drop the newest complete record on pressure, keep cumulative per-stream counters and reserve space for diagnostics. Reset affected filter history on discontinuity. Count USB write failures and BLE enqueue loss independently. Retry transient BLE failures independently of acquisition. Discard stale work across subscriptions. A saturated or absent transport cannot guarantee delivery of its own fault reports. Inspect counters on recovery, surviving links and independent host sequence checks.

**Review questions**

- What does an extra 100 ms of buffering buy during a brief stall versus a permanent throughput deficit?
- Which state would require synchronization if a second task called telemetry_printf?
- If an IMU transaction times out, why does raising acquisition priority alone fail to protect the PPG FIFO?
