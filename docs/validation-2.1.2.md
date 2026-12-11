# 2.1.2 계측 이상값 처리 및 빌드 기록

한국어 | [English](#english)

2.1.2는 채널별 누적 계측기의 원시 카운터가 비현실적으로 변했을 때, 해당 값을 저장 누적 Wh에 바로 더하지 않도록 검사합니다.

- 새 원시 카운터 샘플은 채널별로 한 번씩 처리합니다. 허용 증가량은 샘플 사이의 경과 시간, 채널당 3000W 상한, 10Wh 여유값을 기준으로 계산합니다.
- 이 범위를 넘는 양의 점프는 일단 보류합니다. 새 수준에서 세 번의 새 읽기가 안정적이고 허용 가능한 증가를 보이면 원시 카운터 기준점을 점프값을 누적하지 않은 상태로 다시 잡고, 그 이후의 정상 증가를 추적합니다.
- 감소도 보류합니다. 리셋으로 보이는 새 구간은 세 번의 새 샘플이 감소하지 않고 증가하는지 확인한 뒤 승인하며, 이때 새 구간의 원시값을 기존 누적량에 한 번 더합니다. 24비트 롤오버는 별도 확인하며, 롤오버로 계산한 증가량이 허용 범위 안일 때만 반영합니다.
- 의심 원시값, 대기 중 이벤트, 최근 이벤트 및 거부된 이벤트 수는 `GET /api/energy`에서 확인할 수 있습니다. 진단값은 RAM에만 저장되며 재부팅하면 초기화됩니다. 추가 플래시 쓰기는 발생하지 않습니다.
- 업데이트 전에 이미 크게 증가한 누적량은 이 가드가 복구하거나 낮추지 않습니다. 사용자가 초기화를 원하면 기존 기기 초기화 절차를 이용할 수 있습니다.

빌드 결과: `comMTTL-W01_2.1.2.fwr`, 333,712바이트, Build ID `b71793841086e1a2`, SHA-256 `402fa8307a42207707d75185e672f4314a740bb1a8be4abb44483f6bce60d9cd`.

패키지 왕복, 바이너리/이미지 검사, 메모리 경계 확인 및 ARM 설정 경로 모의 실행을 통과했습니다. 정적 힙 한계와 예약 스택 경계 사이의 여유는 1,080바이트이며 2.1.1은 2,584바이트였습니다. 계측 이상값 처리 변경은 아직 실기에서 검증하지 않았습니다. 자동 빌드와 모의 실행만으로 실제 기기의 모든 계측기 리셋, 카운터 롤오버 또는 일시적 오류에서 올바르게 동작한다고 확정할 수는 없습니다.

## English

2.1.2 filters implausible changes in each channel's raw cumulative meter counter before adding them to the persisted Wh total.

- Each new raw counter sample is processed once per channel. The acceptance limit is based on elapsed time, a 3000 W per-channel ceiling, and a 10 Wh margin.
- A positive jump outside that bound is quarantined. If three fresh readings confirm a stable, plausible progression at the new level, the raw checkpoint is rebased without adding the jump. Normal increments are then tracked from that checkpoint.
- A decrease is quarantined. A reset-like new epoch is accepted only after three fresh, nondecreasing samples; its current raw value is added once to the existing cumulative total. A 24-bit rollover follows a separate confirmation path and is accepted only if its wrapped delta is physically plausible.
- Suspect raw values, pending event type, last event and rejected-event count are exposed by `GET /api/energy`. They are held in RAM only and reset on reboot; they do not create extra flash writes.
- The guard does not repair a cumulative total that was already inflated before upgrading. The user may reset cumulative energy through the existing device procedure if they choose to clear it.

Build result: `comMTTL-W01_2.1.2.fwr`, 333,712 bytes, build ID `b71793841086e1a2`, SHA-256 `402fa8307a42207707d75185e672f4314a740bb1a8be4abb44483f6bce60d9cd`.

The build completed its package round-trip, binary/image checks, memory-boundary assertions and ARM setup-path emulation. It produced 1,080 bytes between the static heap limit and the reserved stack boundary; 2.1.1 produced 2,584 bytes. The anomaly guard has not yet been verified on a physical device. Build and emulation do not establish correct readings for every meter reset, counter wrap or transient fault on hardware.
