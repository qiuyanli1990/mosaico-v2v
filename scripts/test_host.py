#!/usr/bin/env python3
"""Run portable audio-buffer and V2V contract tests with sanitizers."""
import argparse
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cjson-dir", type=Path,
                        default=ROOT / "managed_components/espressif__cjson/cJSON")
    args = parser.parse_args()
    cjson = args.cjson_dir
    if not (cjson / "cJSON.c").is_file():
        raise SystemExit("Configure the IDF project first, or pass --cjson-dir with cJSON.c and cJSON.h")
    with tempfile.TemporaryDirectory(prefix="mosaico-tests-") as directory:
        binary = str(Path(directory) / "test_core")
        cjson_object = str(Path(directory) / "cjson.o")
        subprocess.run([
            "cc", "-std=c11", "-g", "-fsanitize=address,undefined",
            "-Wno-deprecated-declarations", "-I", str(cjson),
            "-c", str(cjson / "cJSON.c"), "-o", cjson_object,
        ], check=True)
        subprocess.run([
            "cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-g",
            "-fsanitize=address,undefined", "-I", str(ROOT / "main"), "-I", str(cjson),
            str(ROOT / "tests/test_core.c"), str(ROOT / "main/pcm_ring.c"),
            str(ROOT / "main/translation_protocol.c"), cjson_object,
            "-o", binary,
        ], check=True)
        subprocess.run([binary], check=True)


if __name__ == "__main__":
    main()
