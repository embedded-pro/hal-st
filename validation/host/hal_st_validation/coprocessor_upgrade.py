"""Bench run of the wireless coprocessor upgrade on a NUCLEO-WB55RG with `hal_st.validation_ble_firmware`.

The `copro` commands are in validation/PROTOCOL.md. The run stages ST's images in internal flash over the terminal,
starts each plan, and opens the group again after each reset that the upgrade causes. Stack sequence:
1.24.0 -> 1.23.0 (downgrade), 1.23.0 -> 1.17.0 (downgrade, legacy footer), 1.17.0 -> 1.24.0 (upgrade through a
delete: the journal sits in the install area of the new stack). The upgrade services are checked for refusals only:
they cannot be downgraded.
"""

from __future__ import annotations

import argparse
import sys
import time
import urllib.request
import zlib
from collections import deque
from dataclasses import dataclass
from pathlib import Path

import serial

CHUNK = 112
PAGE = 0x1000
DEFAULT_JOURNAL_PAGE = 147
SERVICES_SLOT = 0
STACK_SLOTS = (1, 2)
PLAN_TIMEOUT_S = 900.0
CUBE_WB = "https://raw.githubusercontent.com/STMicroelectronics/STM32CubeWB/{tag}/Projects/STM32WB_Copro_Wireless_Binaries/STM32WB5x/{name}"
STACK = "stm32wb5x_BLE_Stack_full_fw.bin"
# Saved name: (STM32CubeWB tag, file name)
IMAGES = {
    "full_v1.17.0.bin": ("v1.17.0", STACK),
    "full_v1.23.0.bin": ("v1.23.0", STACK),
    "full_v1.24.0.bin": ("v1.24.0", STACK),
    "fus_1.2.0.bin": ("v1.24.0", "stm32wb5x_FUS_fw_for_fus_0_5_3.bin"),
    "fus_2.2.0.bin": ("v1.24.0", "stm32wb5x_FUS_fw.bin"),
}


class BenchError(RuntimeError):
    pass


@dataclass(frozen=True)
class Image:
    name: str
    data: bytes

    @classmethod
    def load(cls, directory: Path, name: str) -> Image:
        return cls(name, (directory / name).read_bytes())


def fields(line: str) -> dict[str, str]:
    return dict(token.split("=", 1) for token in line.split() if "=" in token)


class Board:
    def __init__(self, port: str, baudrate: int, log: bool) -> None:
        self._serial = serial.Serial(port, baudrate, timeout=0.1)
        self._buffer = ""
        self._lines: deque[str] = deque()
        self._log = log
        self.boots = 0

    def line(self, timeout: float) -> str | None:
        """The firmware sends `\\r\\n` before a line, not after it: a line ends at the next one or when the port is quiet."""
        deadline = time.monotonic() + timeout
        while not self._lines and time.monotonic() < deadline:
            received = self._serial.read(4096).decode(errors="replace")
            *complete, self._buffer = (self._buffer + received).split("\n")
            if not received and self._buffer.strip():
                complete.append(self._buffer)
                self._buffer = ""
            self._lines.extend(text.strip() for text in complete if text.strip().startswith(("OK", "ERR", "EVT")))
        return self._report(self._lines.popleft()) if self._lines else None

    def _report(self, line: str) -> str:
        if self._log:
            print(f"  < {line[:200]}")
        if line.startswith("EVT boot"):
            self.boots += 1
        return line

    def send(self, text: str) -> None:
        if self._log and not text.startswith("copro.write"):
            print(f"  > {text}")
        self._serial.write((text + "\r\n").encode())

    def command(self, text: str, timeout: float = 30.0) -> str:
        self.send(text)
        deadline = time.monotonic() + timeout
        while (line := self.line(max(0.0, deadline - time.monotonic()))) is not None:
            if line.startswith(("OK", "ERR")):
                if line.startswith("ERR"):
                    raise BenchError(f"{text.split()[0]}: {line}")
                return line
        raise BenchError(f"{text.split()[0]}: no answer")

    def event(self, prefix: str, timeout: float) -> str:
        deadline = time.monotonic() + timeout
        while (line := self.line(max(0.0, deadline - time.monotonic()))) is not None:
            if line.startswith(prefix):
                return line
        raise BenchError(f"no '{prefix}' within {timeout} s")


class Coprocessor:
    def __init__(self, board: Board) -> None:
        self.board = board
        self.journal = DEFAULT_JOURNAL_PAGE

    def open(self, journal: int | None = None) -> dict[str, str]:
        """Open the group and wait for the first outcome; a plan in the journal continues from here."""
        if journal is not None:
            self.journal = journal
        self.board.command(f"copro.open journal={self.journal}")
        return fields(self.board.event("EVT copro outcome", 30.0))

    def reset(self, journal: int | None = None) -> dict[str, str]:
        self.board.send("reset")
        self.board.event("EVT boot", 10.0)
        return self.open(journal)

    def info(self) -> dict[str, str]:
        return fields(self.board.command("copro.info"))

    def stage(self, slot: int, image: Image) -> dict[str, str]:
        self.board.command(f"copro.begin {slot} {len(image.data)}", timeout=60.0)
        started = time.monotonic()
        for offset in range(0, len(image.data), CHUNK):
            self.board.command("copro.write " + image.data[offset : offset + CHUNK].hex())
        check = fields(self.board.command(f"copro.end crc=0x{zlib.crc32(image.data):08x}", timeout=60.0))
        print(f"  staged {image.name} in slot {slot} in {time.monotonic() - started:.0f} s: {check}")
        if check.get("check") != "none":
            raise BenchError(f"{image.name}: image check {check}")
        return check

    def discard_all(self) -> None:
        for slot in (SERVICES_SLOT, *STACK_SLOTS):
            self.board.command(f"copro.discard {slot}", timeout=60.0)

    def plan(self, downgrade: bool = False) -> dict[str, str]:
        return fields(self.board.command(f"copro.plan downgrade={int(downgrade)}"))

    def run(self, downgrade: bool) -> dict[str, str]:
        """Start the plan; open the group again after each reset until the plan ends."""
        print(f"  start: {self.board.command(f'copro.start downgrade={int(downgrade)}')}")
        deadline = time.monotonic() + PLAN_TIMEOUT_S
        while time.monotonic() < deadline:
            line = self.board.line(deadline - time.monotonic())
            if line is None:
                break
            if line.startswith("EVT boot"):
                self.board.command(f"copro.open journal={self.journal}")
            elif line.startswith("EVT copro outcome"):
                outcome = fields(line)
                if outcome["outcome"] in ("plandone", "stepfailed", "powercyclerequired"):
                    return outcome
        raise BenchError("plan did not end")


def expect(condition: bool, text: str) -> None:
    print(f"  {'PASS' if condition else 'FAIL'}: {text}")
    if not condition:
        raise BenchError(text)


def services_refused(coprocessor: Coprocessor, images: Path) -> None:
    print("upgrade services: older or equal images are refused")
    coprocessor.discard_all()
    for name in ("fus_1.2.0.bin", "fus_2.2.0.bin"):
        if not (images / name).exists():
            print(f"  skip {name}: not in {images}")
            continue
        coprocessor.stage(SERVICES_SLOT, Image.load(images, name))
        plan = coprocessor.plan(downgrade=True)
        expect(plan["refusal"] == "nothingtodo", f"{name}: {plan}")
        coprocessor.board.command(f"copro.discard {SERVICES_SLOT}", timeout=60.0)


def stack_change(coprocessor: Coprocessor, image: Image, version: str, downgrade: bool, journal: int) -> None:
    print(f"stack -> {version} ({'downgrade' if downgrade else 'upgrade'}, journal page {journal})")
    coprocessor.reset(journal)
    coprocessor.discard_all()
    coprocessor.stage(STACK_SLOTS[0], image)
    if downgrade:
        expect(coprocessor.plan(downgrade=False)["refusal"] == "nothingtodo", "a downgrade needs the option")
    plan = coprocessor.plan(downgrade=downgrade)
    print(f"  plan: {plan}")
    expect(plan["refusal"] == "none", "plan accepted")
    outcome = coprocessor.run(downgrade)
    expect(outcome["outcome"] == "plandone", f"plan done: {outcome}")
    state = coprocessor.reset(DEFAULT_JOURNAL_PAGE)
    expect(state.get("stack") == version and state.get("running") == "ws", f"stack {version} runs after a reset: {state}")


def fetch(images: Path) -> None:
    images.mkdir(parents=True, exist_ok=True)
    for saved, (tag, name) in IMAGES.items():
        if not (images / saved).exists():
            print(f"fetch {saved} from STM32CubeWB {tag}")
            urllib.request.urlretrieve(CUBE_WB.format(tag=tag, name=name), images / saved)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--port", required=True)
    parser.add_argument("--baudrate", type=int, default=921600)
    parser.add_argument("--images", type=Path, required=True, help="folder with the images (names in IMAGES)")
    parser.add_argument("--fetch", action="store_true", help="download the missing images from STM32CubeWB first")
    parser.add_argument("--steps", default="refusals,1.23.0,1.17.0,1.24.0")
    parser.add_argument("--log", action="store_true")
    arguments = parser.parse_args(argv)

    if arguments.fetch:
        fetch(arguments.images)

    coprocessor = Coprocessor(Board(arguments.port, arguments.baudrate, arguments.log))
    print(f"start: {coprocessor.reset()}")
    print(f"info: {coprocessor.info()}")
    print(f"layout: {coprocessor.board.command('copro.layout')}")

    try:
        for step in arguments.steps.split(","):
            if step == "refusals":
                services_refused(coprocessor, arguments.images)
                continue
            current = coprocessor.info()
            image = Image.load(arguments.images, f"full_v{step}.bin")
            downgrade = tuple(map(int, step.split("."))) < tuple(map(int, current["stack"].split(".")))
            # The journal in the last page below the running stack forces the delete path
            journal = DEFAULT_JOURNAL_PAGE if downgrade else int(current["sfsa"]) // PAGE - 1
            stack_change(coprocessor, image, step, downgrade, journal)
    except BenchError as error:
        print(f"FAILED: {error}")
        return 1

    print(f"end: {coprocessor.reset()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
