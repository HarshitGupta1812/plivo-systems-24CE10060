# NOTES.md

## Final Design Summary
The system uses hybrid FEC (XOR parity, group size 2) + selective NACK retransmission over UDP. Each pair of consecutive frames produces a 166-byte FEC parity packet (50% FEC overhead). The receiver delivers frames to the player immediately upon receipt — no jitter buffer is needed since the harness player accepts frames in any order and judges each against its individual deadline. Immediate NACK-on-gap-detection sends a retransmission request as soon as a missing frame is noticed, though under high-delay profiles NACKs rarely complete a full round trip in time.

## Recommended Grading Delay
Conservative recommendation for unseen profiles: `delay_ms=100`. For mild profiles (~2% loss, 10–40ms delay): `delay_ms=60` is sufficient. Profile B (5% loss, 20–80ms delay) requires `delay_ms=100` minimum — measured at 0.80% misses. Going below 100ms causes FEC parity packets to arrive after deadline for the first frame in each group.

## Known Weaknesses
FEC group size 2 can recover at most one lost frame per pair; if both frames in a group are lost (P≈0.25% at 5% independent loss), recovery depends on NACK retransmission. Under Profile B, NACK round trips (40–160ms) rarely fit within the remaining time budget, so double-loss events in a group are essentially unrecoverable. Burst loss profiles (Gilbert-Elliott model) with burst length ≥2 would defeat contiguous FEC grouping.

## Key Tradeoffs
FEC group size 2 (vs baseline 4) doubles the parity overhead (25%→50%) but dramatically improves per-frame recovery probability (81%→90% given the frame was dropped). Measured total overhead is 1.60–1.84× depending on profile — well within the 2.0× cap. NACK aggressiveness was deliberately reduced (50ms cooldown) after measurements showed it contributed bandwidth with negligible recovery benefit under high-delay conditions.
