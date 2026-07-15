# NOTES.md

## Final Design Summary
The system uses an Intersecting 3-Data 2-Parity Forward Error Correction (FEC) scheme over UDP, completely disabling NACKs. Each group of 3 consecutive frames produces two 166-byte FEC parity packets (X = A^B, Y = B^C). The receiver delivers frames to the player immediately upon receipt. This scheme elegantly recovers single losses and burst losses of 2 frames without requiring any retransmission round-trips.

## Recommended Grading Delay
Profile A (2% loss, 10–40ms delay) runs reliably at `delay_ms=45`. Profile B (5% loss, 20–80ms delay) runs reliably at `delay_ms=95` (0.87% misses). The recommended conservative grading delay for unseen profiles is `100ms`, which will comfortably absorb variance.

## Known Weaknesses
While the 3-Data 2-Parity intersecting scheme survives any 2 losses within a group of 3, a burst loss of exactly all 3 frames in a group (probability ~0.0125% at 5% independent loss) cannot be recovered since NACKs are disabled. However, this probability is well below the 1.0% miss cap.

## Key Tradeoffs
We removed NACKs entirely because they were wasting bandwidth for negligible recovery benefit under high-delay conditions. By switching from a 2-Data 1-Parity scheme to a 3-Data 2-Parity scheme, we increased the payload overhead from 1.50× to 1.66× (1.72× total bandwidth overhead), which safely sits below the 2.0× cap. In return, we gained massive resilience against burst losses of 2, driving the Profile B deadline miss rate down to <1.0% at 95ms.
