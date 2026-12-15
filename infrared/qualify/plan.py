"""Choose assemblies, timing and circumstances before observing either player."""

import shlex
from dataclasses import dataclass


@dataclass(frozen=True)
class Trial:
    name: str
    count: int = 1
    clock: str = "grid"
    lumped: bool = False
    edge_fc: float = 0
    step_mv: float = 0
    stagger_ms: float | None = None
    turn_ms: float | None = None
    noise_mv: float = 2
    tip_mm: float | None = None

    @property
    def searching(self):
        return self.turn_ms is not None or self.stagger_ms is not None

    def label(self):
        if self.name in ("match", "route"):
            return self.name
        suffix = "-fixed" if self.lumped else ""
        for key, value in self.conditions():
            suffix += f"-{key.split('-')[0]}{value:g}"
        return f"{self.name}-{self.clock}" + suffix

    def conditions(self):
        if self.edge_fc:
            yield "edge-fc", self.edge_fc
        if self.step_mv:
            yield "step-mv", self.step_mv
        if self.stagger_ms is not None:
            yield "stagger-ms", self.stagger_ms
        if self.turn_ms is not None:
            yield "turn-ms", self.turn_ms
        if self.tip_mm is not None:
            yield "tip-mm", self.tip_mm

    def command(self, binary, first):
        cmd = [binary, f"--{self.name}"]
        if self.name not in ("match", "route"):
            cmd.extend(
                [
                    str(first),
                    str(self.count),
                    self.clock,
                    str(self.noise_mv),
                    str(int(self.lumped)),
                ]
            )
            if self.name != "diversity":
                cmd.extend(
                    [
                        str(self.edge_fc),
                        str(self.step_mv),
                        "draw" if self.stagger_ms is None else str(self.stagger_ms),
                        "still" if self.turn_ms is None else str(self.turn_ms),
                    ]
                )
                if self.tip_mm is not None:
                    cmd.append(str(self.tip_mm))
        return cmd

    def repeat(self, first):
        cmd = ["infrared/run", self.name]
        if self.name not in ("match", "route"):
            cmd.extend(
                [
                    "--first",
                    str(first),
                    "--timing",
                    self.clock,
                    "--noise-mv",
                    str(self.noise_mv),
                ]
            )
            if self.name not in ("twins", "cards"):
                cmd.extend(["--count", str(self.count)])
            if self.lumped:
                cmd.append("--lumped")
            for key, value in self.conditions():
                cmd.extend([f"--{key}", str(value)])
        return shlex.join(cmd)


def studies(full):
    # Only the job and physical set points determine the sample. All timing
    # and circuit alternatives see the same assemblies and external clocks.
    yield Trial("route")
    yield Trial("match")
    yield Trial("twins")
    yield Trial("trips", 6 if full else 1, "heavy")
    yield Trial("distance", 12 if full else 3)
    yield Trial("bearing", 12 if full else 3)
    for name, quick, deep in [
        ("field", 32, 192),
        ("shade", 6, 48),
        ("visits", 12, 64),
        ("weak", 6, 36),
        ("fringe", 12, 96),
        ("diversity", 80, 640),
    ]:
        for clock in ("grid", "heavy"):
            yield Trial(name, deep if full else quick, clock)
    for name, size in (("field", 96), ("visits", 32)):
        for clock in ("grid", "heavy"):
            yield Trial(name, size if full else 8, clock, edge_fc=50, step_mv=4)
        # The press is the unit of success for an arrival. Vary the
        # order and the opportunity, including a late aligned start.
        for gap, turn in [(0, None), (-450, 500), (710, 820), (1500, None)]:
            if full or gap == -450:
                yield Trial(
                    name,
                    24 if full else 4,
                    edge_fc=50,
                    step_mv=4,
                    stagger_ms=gap,
                    turn_ms=turn,
                )
    # Repeat the same placements aiming at the visible diode as in the player guide.
    yield Trial("dome", 192 if full else 32)
    if full:
        yield Trial("tilt", 192)
        yield Trial("trips", 6, "grid")
        yield Trial("cards")
        for clock, fixed in (("busy", False), ("posted", False), ("grid", True)):
            yield Trial("field", 96, clock, fixed)
            yield Trial("visits", 32, clock, fixed)
            yield Trial("diversity", 256, clock, fixed)
