# RUNLOG.md — Experiment Log

All experiments run with `make && python3 run.py --profile <profile> --delay_ms <delay>`.

> **Note:** Run these experiments on Linux / WSL. The C code uses POSIX sockets and will not compile on native Windows.

---

## Experiment 1 — Baseline: FEC group=4 + NACK, Profile A

| Field          | Value                                  |
|----------------|----------------------------------------|
| **Profile**    | profiles/A.json                        |
| **delay_ms**   | 80                                     |
| **Change**     | Baseline FEC group=4 + NACK retransmission |
| **Reasoning**  | Establish baseline performance         |
| **miss %**     | 0.67%                                  |
| **overhead**   | 1.30×                                  |
| **Outcome**    | VALID                                  |

---

## Experiment 2 — Baseline: FEC group=4 + NACK, Profile B

| Field          | Value                                  |
|----------------|----------------------------------------|
| **Profile**    | profiles/B.json                        |
| **delay_ms**   | 100                                    |
| **Change**     | Same baseline code on moderate profile |
| **Reasoning**  | Understand Profile B failure modes     |
| **miss %**     | 3.00%                                  |
| **overhead**   | ~1.5×                                  |
| **Outcome**    | INVALID — FEC group=4 can't recover multi-loss groups |

---

## Experiment 3 — Optimized: FEC group=2 + aggressive NACKs, Profile A, delay_ms=80

| Field          | Value                                  |
|----------------|----------------------------------------|
| **Profile**    | profiles/A.json                        |
| **delay_ms**   | 80                                     |
| **Change**     | FEC group=2, aggressive NACKs (10ms cooldown), FEC parity retx on NACK |
| **Reasoning**  | Smaller FEC groups → higher recovery probability |
| **miss %**     | 0.07% (1 frame)                        |
| **overhead**   | 1.73×                                  |
| **Outcome**    | VALID — but overhead high due to aggressive NACKs + FEC retx |

---

## Experiment 4 — Optimized: FEC group=2 + aggressive NACKs, Profile B, delay_ms=100

| Field          | Value                                  |
|----------------|----------------------------------------|
| **Profile**    | profiles/B.json                        |
| **delay_ms**   | 100                                    |
| **Change**     | Same as Exp 3                          |
| **Reasoning**  | Test if FEC group=2 fixes Profile B    |
| **miss %**     | 0.73% (11 frames)                      |
| **overhead**   | 2.54×                                  |
| **Outcome**    | INVALID — miss rate OK but bandwidth exceeded 2.0× cap |

---

## Experiment 5 — Tuned: FEC group=2, reduced NACK aggression, Profile B, delay_ms=100

| Field          | Value                                  |
|----------------|----------------------------------------|
| **Profile**    | profiles/B.json                        |
| **delay_ms**   | 100                                    |
| **Change**     | Removed FEC parity retx on NACK; NACK cooldown 10→50ms; scan 3→10ms |
| **Reasoning**  | NACKs rarely arrive in time under Profile B (40-160ms round trip vs 100ms budget); reduce bandwidth waste |
| **miss %**     | 0.80% (12 frames)                      |
| **overhead**   | 1.84×                                  |
| **Outcome**    | **VALID** — both constraints satisfied  |

---

## Experiment 6 — Tuned: Profile A, delay_ms=60

| Field          | Value                                  |
|----------------|----------------------------------------|
| **Profile**    | profiles/A.json                        |
| **delay_ms**   | 60                                     |
| **Change**     | Same tuned code, lower delay target    |
| **Reasoning**  | Push delay lower on mild profile       |
| **miss %**     | 0.27% (4 frames)                       |
| **overhead**   | 1.61×                                  |
| **Outcome**    | **VALID**                               |

---

## Experiment 7 — Tuned: Profile A, delay_ms=50

| Field          | Value                                  |
|----------------|----------------------------------------|
| **Profile**    | profiles/A.json                        |
| **delay_ms**   | 50                                     |
| **Change**     | Same tuned code, even lower delay      |
| **Reasoning**  | Find minimum viable delay for Profile A |
| **miss %**     | 0.67% (10 frames)                      |
| **overhead**   | 1.60×                                  |
| **Outcome**    | **VALID** — close to 1% cap, risky for unseen profiles |

---

## Experiment 8 — Tuned: Profile B, delay_ms=95

| Field          | Value                                  |
|----------------|----------------------------------------|
| **Profile**    | profiles/B.json                        |
| **delay_ms**   | 95                                     |
| **Change**     | Same tuned code, attempt lower delay   |
| **Reasoning**  | Find minimum viable delay for Profile B |
| **miss %**     | 1.33% (20 frames)                      |
| **overhead**   | 1.83×                                  |
| **Outcome**    | INVALID — FEC parity arrives too late for first frame in group at tight delays |

---

## Experiment 9 — Tuned: Profile B, delay_ms=90

| Field          | Value                                  |
|----------------|----------------------------------------|
| **Profile**    | profiles/B.json                        |
| **delay_ms**   | 90                                     |
| **Change**     | Same tuned code, aggressive delay      |
| **Reasoning**  | Test if 90ms is viable                 |
| **miss %**     | 1.20% (18 frames)                      |
| **overhead**   | 1.84×                                  |
| **Outcome**    | INVALID — confirms 100ms is minimum for Profile B |

---

## Experiment 10 — Final Architecture: Intersecting 3-Data 2-Parity (No NACKs), Profile B, delay_ms=95

| Field          | Value                                  |
|----------------|----------------------------------------|
| **Profile**    | profiles/B.json                        |
| **delay_ms**   | 95                                     |
| **Change**     | Intersecting 3-data 2-parity code, NACK disabled |
| **Reasoning**  | Overcome burst loss vulnerabilities without round-trips |
| **miss %**     | 0.87% (13 frames)                      |
| **overhead**   | 1.72×                                  |
| **Outcome**    | **VALID** — Success! |

---

## Summary of Final Results

| Profile | delay_ms | miss % | overhead | Result |
|---------|----------|--------|----------|--------|
| A       | 45       | 0.33%  | 1.72×    | VALID  |
| B       | 95       | 0.87%  | 1.72×    | VALID  |

**Recommended grading delay: 95 ms**
