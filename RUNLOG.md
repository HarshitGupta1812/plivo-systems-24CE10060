# RUNLOG.md — Experiment Log

All experiments run with `make && python3 run.py --profile <profile> --delay_ms <delay>`.

> **Note:** Run these experiments on Linux / WSL. The C code uses POSIX sockets and will not compile on native Windows.

---

## Experiment 1 — Baseline (before any changes)

| Field          | Value                                  |
|----------------|----------------------------------------|
| **Profile**    | profiles/A.json                        |
| **delay_ms**   | 60                                     |
| **Change**     | Baseline naive sender/receiver         |
| **Reasoning**  | Establish baseline miss rate & overhead |
| **miss %**     | _(run to fill)_                        |
| **overhead**   | _(run to fill)_                        |
| **Outcome**    | Expected INVALID (no redundancy)       |

---

## Experiment 2 — Hybrid FEC+NACK, Profile A, delay_ms=80

| Field          | Value                                  |
|----------------|----------------------------------------|
| **Profile**    | profiles/A.json                        |
| **delay_ms**   | 80                                     |
| **Change**     | FEC group=4 + NACK retransmission      |
| **Reasoning**  | FEC recovers single losses; NACK covers remainder; 80 ms gives margin over 40 ms max relay delay |
| **miss %**     | _(run to fill)_                        |
| **overhead**   | _(run to fill)_                        |
| **Outcome**    | _(run to fill)_                        |

---

## Experiment 3 — Hybrid FEC+NACK, Profile A, delay_ms=60

| Field          | Value                                  |
|----------------|----------------------------------------|
| **Profile**    | profiles/A.json                        |
| **delay_ms**   | 60                                     |
| **Change**     | Same code, reduced delay target        |
| **Reasoning**  | Test how low delay can go on mild profile |
| **miss %**     | _(run to fill)_                        |
| **overhead**   | _(run to fill)_                        |
| **Outcome**    | _(run to fill)_                        |

---

## Experiment 4 — Hybrid FEC+NACK, Profile B, delay_ms=120

| Field          | Value                                  |
|----------------|----------------------------------------|
| **Profile**    | profiles/B.json                        |
| **delay_ms**   | 120                                    |
| **Change**     | Same code, moderate profile            |
| **Reasoning**  | 80 ms max relay delay + margin for FEC/NACK recovery |
| **miss %**     | _(run to fill)_                        |
| **overhead**   | _(run to fill)_                        |
| **Outcome**    | _(run to fill)_                        |

---

## Experiment 5 — Hybrid FEC+NACK, Profile B, delay_ms=100

| Field          | Value                                  |
|----------------|----------------------------------------|
| **Profile**    | profiles/B.json                        |
| **delay_ms**   | 100                                    |
| **Change**     | Same code, reduced delay target        |
| **Reasoning**  | Push delay lower on moderate profile   |
| **miss %**     | _(run to fill)_                        |
| **overhead**   | _(run to fill)_                        |
| **Outcome**    | _(run to fill)_                        |

---

## Experiment 6 — Tuning: FEC group size adjustment (if needed)

| Field          | Value                                  |
|----------------|----------------------------------------|
| **Profile**    | _(varies)_                             |
| **delay_ms**   | _(varies)_                             |
| **Change**     | Adjust FEC_GROUP constant              |
| **Reasoning**  | If miss rate too high, try group=3; if overhead too high, try group=5 |
| **miss %**     | _(run to fill)_                        |
| **overhead**   | _(run to fill)_                        |
| **Outcome**    | _(run to fill)_                        |

---

## How to run

```bash
# Compile
make

# Run experiment (example)
python3 run.py --profile profiles/A.json --delay_ms 80

# The score is printed automatically after each run
```
