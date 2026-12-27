# Documentation index

## Current system and team workflow

- [FreeRTOS developer guide](rtos_architecture.md)
- [FreeRTOS validation and review](rtos_validation.md)
- [VitalWard overview, final results and quick start](../README.md)
- [Operating reference: wiring, firmware and detailed commands](operating_reference.md)
- [Tool catalogue: primary commands, fallbacks and shared modules](../tools/README.md)
- [Data collection and labelling protocol](data_collection_protocol.md)
- [USB/BLE transport and validation procedure](ble_transport.md)
- [Offline BP pipeline, model packages and prediction](bp_pipeline.md)
- [Setup-aware legacy/new-housing Ridge development](bp_combined_housing.md)
- [Strict and gap-tolerant feasibility policies](archive/bp_recovery_comparison.md#separate-gap-tolerant-feasibility-policy)
- [PPG clock tracking: implementation, bench evidence and limitations](ppg_timestamp_tracking.md)
- [Branches, testing and local-file hygiene](development_workflow.md)

The current live BP path is stationary and quality gated. The opt-in 30-second
policy is experimental. Historical results do not validate a newly soldered unit,
new housing, a new participant or BP during motion.

## Historical evidence and offline experiments

The [archive index](archive/README.md) collects the course results, earlier firmware design, offline experiments, finger trials and soak test. Use the current collection protocol above for new recordings.

Recordings, participant labels, fitted models and generated reports stay in the
ignored local data directories or secure backup, not in documentation or branches.
