# 2.1.2 — Cumulative meter anomaly guard

2.1.2 filters implausible changes in each channel's raw cumulative meter counter
before adding them to the persisted Wh total.

- A single new counter sample is processed once. The acceptance limit is based
  on elapsed time, a 3000 W per-channel ceiling, and a 10 Wh rounding margin.
- A positive jump outside that bound is quarantined. If three fresh readings
  confirm a stable, plausible progression at the new level, the raw checkpoint
  is rebased without adding the jump. Normal increments are then tracked from
  that checkpoint.
- A decrease is quarantined. A reset-like new epoch is accepted only after
  three fresh, nondecreasing samples; its current raw value is added once to the
  existing cumulative total. A 24-bit rollover follows a separate confirmation
  path and is accepted only if its wrapped delta is physically plausible.
- Suspect raw values, pending event type, last event and rejected-event count
  are exposed by `GET /api/energy`. They are held in RAM only and reset on
  reboot; they do not create extra flash writes.
- The guard does not repair a cumulative total that was already inflated before
  upgrading. The user may reset cumulative energy through the existing device
  procedure if they choose to clear it.

Build result: `comMTTL-W01_2.1.2.fwr`, 333,712 bytes, build ID
`b71793841086e1a2`, SHA-256
`402fa8307a42207707d75185e672f4314a740bb1a8be4abb44483f6bce60d9cd`.

The build completed its package round-trip, binary/image checks, memory-boundary
assertions and ARM setup-path emulation. It produced 1,080 bytes between the
static heap limit and the reserved stack boundary; 2.1.1 produced 2,584 bytes.
The anomaly guard has not yet been verified on a physical device. The automated
build/emulation does not establish correct readings for every meter reset,
counter wrap or transient fault on hardware.
