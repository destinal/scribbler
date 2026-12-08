# gd32dump

Reads the whole flash of a GD32 behind Creality's serial boot loader, loader included,
and leaves the chip as it was. It runs on the printer's own Linux.

Everything about it is in [docs/gd32dump.md](../../docs/gd32dump.md): what it does, how
to run and build it, its options, results, and how to test it without hardware.

How reading a K1 bed board's chip (bed0) would presumably work: [bed0.md](bed0.md).

| File | Purpose |
| --- | --- |
| `gd32dump.c` | The program (one C file for the printer's MIPS SoC) |
| `gd32dump.py` | The same tool in Python, for a printer that has Python and pyserial ([details](../../docs/gd32dump.md#the-python-version)) |
| `stream.S` | The 56-byte dumper it uploads |
| `fake-loader.py` | A fake loader on a pseudo-terminal, for testing without hardware |
| `bed0.md` | The plan for reading bed0, not yet tried on a real board |
