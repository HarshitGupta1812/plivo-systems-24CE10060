# NOTES.md

## Final Design Summary
The system uses a hybrid FEC + selective NACK retransmission protocol over UDP to achieve reliable real-time frame delivery with minimal playback delay. The sender wraps each 164-byte harness frame with a 1-byte type tag (165 bytes on wire), accumulates XOR parity over groups of 4 frames, and emits a 166-byte FEC parity packet per group (25% FEC overhead). The receiver delivers each frame to the player immediately upon receipt—no jitter buffer reordering is needed because the harness player accepts frames in any order and judges each against its individual deadline.

## Recommended Grading Delay
For mild profiles (~2% loss, 10–40 ms relay delay): `delay_ms=60`. For moderate profiles (~5% loss, 20–80 ms relay delay): `delay_ms=120`. Conservative recommendation for unseen profiles: `delay_ms=100`.

## Known Weaknesses
XOR FEC can recover at most one lost frame per group of 4; burst losses affecting ≥2 frames in a group fall through to NACK-based retransmission, which requires a full relay round trip (~40–160 ms depending on profile). The NACK feedback channel itself traverses the relay and is subject to loss and delay, making retransmission best-effort rather than guaranteed.

## Key Tradeoffs
FEC group size 4 balances per-group recovery probability (~17–29% of groups have exactly one loss) against bandwidth cost (~1.30× total overhead including headers, FEC, NACKs, and retransmissions—well within the 2.0× cap). Immediate delivery eliminates jitter-buffer latency; the receiver's only buffering is for FEC recovery of missing frames.
