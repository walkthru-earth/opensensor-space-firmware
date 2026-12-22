#!/usr/bin/env python3
"""Model of the file naming rule in record 0007. Not a measurement.

Four stores (three cards and the internal flash), restarts, clock jumps, power
cuts, failed saves and a damaged record. The fault rates are made up. It counts
names given to two different files. Slots and time are in 15 minute units and
minutes. Run it with `python3 0007-slot-name-model.py`, about 15 seconds.
"""

import random
from collections import defaultdict
from concurrent.futures import ProcessPoolExecutor

STEPS = 3000
WORLDS = 1500
RULES = ("by card", "missing is a first boot", "small record", "the record")


class Record:
    """Runs of used slots, slots with more than one file, and the floor."""

    def __init__(self, runs=(), floor=-1, max_runs=8, max_counts=32):
        self.runs = [list(r) for r in runs]
        self.counts, self.floor = {}, floor
        self.max_runs, self.max_counts = max_runs, max_counts

    def used(self, slot):
        return any(a <= slot <= b for a, b in self.runs)

    def pick(self, slot):
        """The next number for the slot, or 0 for a boot name."""
        if slot in self.counts:
            return self.counts[slot] + 1 if self.counts[slot] < 99 else 0
        if not self.used(slot):
            return 1
        return 2 if slot > self.floor else 0

    def save(self, slot, number):
        if number > 1:
            self.counts[slot] = number
            if len(self.counts) > self.max_counts:
                others = [s for s in self.counts if s != slot]
                drop = min(others, key=lambda s: (self.counts[s], s))
                del self.counts[drop]
                self.floor = max(self.floor, drop)
        self.mark(slot)

    def mark(self, slot):
        if self.used(slot):
            return
        for run in self.runs:
            if run[1] + 1 == slot:
                run[1] = slot
                return
        self.runs = sorted([*self.runs, [slot, slot]])
        if len(self.runs) > self.max_runs:
            gaps = [b[0] - a[1] for a, b in zip(self.runs, self.runs[1:])]
            i = gaps.index(min(gaps))
            self.runs[i : i + 2] = [[self.runs[i][0], self.runs[i + 1][1]]]


class SmallRecord(Record):
    """Four runs and only the last slot with its number."""

    def __init__(self, runs=(), floor=-1):
        super().__init__(runs, floor, max_runs=4)

    def pick(self, slot):
        if slot in self.counts:
            return self.counts[slot] + 1 if self.counts[slot] < 99 else 0
        return 0 if self.used(slot) else 1

    def save(self, slot, number):
        self.counts = {slot: number}
        self.mark(slot)


def world(job):
    seed, rule, rate = job
    rng = random.Random(seed)
    stores = [set() for _ in range(4)]
    kind = SmallRecord if rule == "small record" else Record
    record, names = kind(), defaultdict(set)
    minute, offset, store = 15_000_000, 0, 0
    out = dict.fromkeys(("files", "twice", "boot names", "hidden"), 0)
    for _ in range(STEPS):
        slot = (minute + offset) // 15
        held = stores[store]
        if rng.random() < 0.0002 * rate:  # the record is damaged or missing
            if rule == "missing is a first boot":
                record = Record()
            else:
                newest = max((s for s, _ in held), default=0)
                top = max(slot, newest)
                record = kind([[0, top]], top)
        if rule == "by card":
            number = 1
            while (slot, number) in held:
                number += 1
        else:
            number = record.pick(slot)
            if (slot, number) in held or rng.random() < 0.0005 * rate:
                number = 0  # the name is on the card, or the save failed
        if number and rule != "by card":
            record.save(slot, number)
        if rng.random() < 0.004 * rate:  # a cut before the rename, no file
            minute += rng.randint(0, 3)
            continue
        out["files"] += 1
        if number:
            out["twice"] += number in names[slot]
            names[slot].add(number)
            held.add((slot, number))
        else:
            out["boot names"] += 1
        event = rng.random() / rate
        if event < 0.05:  # restart or FLUSH
            minute += rng.randint(0, 3)
        elif event < 0.06:  # another card, or the flash
            store = rng.randrange(4)
            minute += rng.randint(0, 5)
        elif event < 0.07:  # the clock jumps, or is right again
            offset += rng.choice([-3, -20, -90, -1440, 30, 600, 1440, *[-offset] * 3])
        elif event < 0.075:  # off for some hours or days
            minute += rng.randint(60, 4000)
        else:
            minute += 15
    for used in names.values():
        out["hidden"] += sum(not {n - 1, n - 2} & (used | {0}) for n in used)
    return out


def main():
    print(
        f"{'rule':26}{'rate':>6}{'files':>9}{'twice':>7}{'boot names':>12}{'hidden':>8}"
    )
    with ProcessPoolExecutor(4) as pool:
        for rate in (0.1, 1):
            for rule in RULES:
                jobs = [(seed, rule, rate) for seed in range(WORLDS)]
                rows = list(pool.map(world, jobs, chunksize=10))
                total = {key: sum(row[key] for row in rows) for key in rows[0]}
                print(
                    f"{rule:26}{rate:>6}"
                    + "".join(f"{total[k]:>{w}}" for k, w in zip(total, (9, 7, 12, 8)))
                )


if __name__ == "__main__":
    main()
