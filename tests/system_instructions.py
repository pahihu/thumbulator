"""Run with python3 regress/system_instructions.py [./thumbulator]."""

import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path


START = 0x40
FAULT = 0x80
TICK = 0x90
HALT = (0x20F0, 0x0600, 0x6000)  # movs r0,#0xf0; lsls r0,#24; str r0,[r0]


def rom_image(code, *, fault=(), tick=(), tail=(), sp=0x40010000):
    rom = bytearray(TICK + 2 * len(tick))
    struct.pack_into("<II", rom, 0, sp, START | 1)
    struct.pack_into("<I", rom, 12, FAULT | 1 if fault else 0)
    struct.pack_into("<I", rom, 60, TICK | 1 if tick else 0)
    for address, words in ((START, code + tail), (FAULT, fault), (TICK, tick)):
        struct.pack_into("<" + "H" * len(words), rom, address, *words)
    return rom


def run(sim, path, rom, *, wake=False):
    path.write_bytes(rom)
    with subprocess.Popen([sim, "-s", path], stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE) as proc:
        try:
            if wake:
                try:
                    proc.wait(timeout=0.15)
                except subprocess.TimeoutExpired:
                    pass
                else:
                    raise AssertionError("wait instruction completed before host input")
            stdout, stderr = proc.communicate(b"\0" if wake else b"", timeout=3)
            assert proc.returncode == 0, stderr
            return stdout.decode(), stderr.decode()
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait()


def check(sim, path):
    barriers = (0xF3BF, 0x8F5F, 0xF3BF, 0x8F4F, 0xF3BF, 0x8F6F, 0xF3BF, 0x8F60)
    output, trace = run(sim, path, rom_image(barriers + (0xBF00, 0xBF10, 0xBF50) + HALT))
    for address, encoding in (
        (0x40, "F3BF 0x8F5F dmb"),
        (0x44, "F3BF 0x8F4F dsb"),
        (0x48, "F3BF 0x8F6F isb"),
        (0x4C, "F3BF 0x8F60 isb"),
        (0x50, "BF00 nop"),
        (0x52, "BF10 yield"),
        (0x54, "BF50 nop"),
    ):
        assert f"0x{address:08X}: 0x{encoding}" in trace, trace
    assert "instructions 10 " in output, output

    # BL +2 and BL +0x400002 both reach the same ROM location via mirroring.
    for second, target in ((0xF801, 0x46), (0xF001, 0x400046)):
        rom = rom_image((0xF000, second, 0xE000, 0x4770) + HALT)
        _, trace = run(sim, path, rom)
        assert f"bl    0x{target:08X}" in trace, trace
        assert f"0x{target:08X}: 0x4770 bx" in trace, trace
        assert "0x00000044: 0xE000 b" in trace and "str" in trace, trace

    # A backwards BL must sign-extend its offset and return past both halfwords.
    _, trace = run(sim, path, rom_image((0xE000, 0x4770, 0xF7FF, 0xFFFD) + HALT))
    assert "bl    0x00000042" in trace and "0x00000048: 0x20F0" in trace, trace

    for words in ((0xF3BF, 0x8F3F), (0xE800, 0x2000)):
        _, trace = run(sim, path, rom_image(words + HALT))
        assert f"invalid instruction 0x00000040 0x{words[0]:04X} 0x{words[1]:04X}" in trace, trace
        assert "0x00000042:" not in trace, trace

    for words, mnemonic in (((0xDEFF,), "udf #255"), ((0xF7FA, 0xA123), "udf.w #41251")):
        # At the fault, increment the stacked PC by the width of UDF and return.
        handler = (0x9806, 0x3000 + 2 * len(words), 0x9006, 0x4770)
        fault_address = START + 2
        rom = rom_image((0x2007,) + words + HALT, fault=handler, sp=0x40010004)
        _, trace = run(sim, path, rom)
        assert mnemonic in trace and "0x00000080:" in trace, trace
        next_address = fault_address + 2 * len(words)
        assert f"0x{next_address:08X}: 0x20F0" in trace, trace
        assert "invalid instruction" not in trace and "str" in trace, trace

    _, trace = run(sim, path, rom_image((0xDE00,)))
    assert "invalid HardFault vector" in trace, trace
    _, trace = run(sim, path, rom_image((0xDE00,), fault=(0xDE00,)))
    assert "HardFault lockup at 0x00000080" in trace, trace

    # SEV releases the first WFE only. A NUL host byte releases the next wait.
    for code in ((0xBF30,), (0xBF20,), (0xBF40, 0xBF20, 0xBF20), (0xBF40, 0xBF30)):
        _, trace = run(sim, path, rom_image(code + HALT), wake=True)
        assert "str" in trace, trace

    # Configure SysTick with a 64-clock reload and return without reading CSR.
    for wait in (0xBF20, 0xBF30):
        code = (0x4805, 0x2140, 0x6041, 0x2107, 0x6001, wait) + HALT
        tail = (0, 0, 0, 0xE010, 0xE000)  # pad to the literal at 0x58
        output, trace = run(sim, path, rom_image(code, tick=(0x4770,), tail=tail))
        assert re.search(r"0x0000004A: .*wf[ei]\n--- 0x00000090: .*bx    r14\n"
                         r"--- 0x0000004C:", trace), trace
        assert "systick_ints 1" in output, output

    # HardFault in the SysTick handler returns to that handler before thread code.
    handler = (0x9806, 0x3002, 0x9006, 0x4770)
    code = (code[0], 0x2180) + code[2:]  # allow time for both exception frames
    image = rom_image(code, fault=handler, tick=(0xDE00, 0x4770), tail=tail)
    output, trace = run(sim, path, image)
    assert "0x00000090: 0xDE00 udf" in trace, trace
    assert "0x00000092: 0x4770 bx" in trace and "0x0000004C:" in trace, trace
    assert "systick_ints 1" in output, output


if __name__ == "__main__":
    executable = Path(sys.argv[1] if len(sys.argv) > 1 else "thumbulator").resolve()
    with tempfile.TemporaryDirectory() as directory:
        check(executable, Path(directory) / "test.bin")
    print("Thumb system instruction checks passed")
