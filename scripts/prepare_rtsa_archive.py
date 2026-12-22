"""Isolate RTSA's bundled Opus symbols from the ESP audio codec archive."""

import subprocess
import sys
import tempfile
from pathlib import Path


def defined_symbols(nm, archive):
    output = subprocess.run(
        [nm, "-P", "-A", "-g", "--defined-only", archive],
        check=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    ).stdout
    return {
        symbol.split()[0]
        for line in output.splitlines()
        if (symbol := line.rpartition("]: ")[2].strip())
    }


def main():
    nm, objcopy, rtsa, esp_audio_codec, output = sys.argv[1:]
    shared = defined_symbols(nm, rtsa) & defined_symbols(nm, esp_audio_codec)
    output = Path(output)
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        symbols = Path(tmp) / "symbols.txt"
        archive = Path(tmp) / output.name
        symbols.write_text(
            "".join(f"{name} mosaico_rtsa_{name}\n" for name in sorted(shared)),
            encoding="ascii",
        )
        # Rename both definitions and references within the archive.
        subprocess.run(
            [objcopy, "--redefine-syms", symbols, rtsa, archive], check=True
        )
        archive.replace(output)


if __name__ == "__main__":
    main()
