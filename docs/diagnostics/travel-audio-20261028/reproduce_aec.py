#!/usr/bin/env python3
"""Regression-check the current AEC frame wrapper; DSP is an identity stub.

The original diagnostic reproduced FIFO defects; after the fix this checks complete
frame processing and reset behavior, not ESP-SR echo cancellation quality.
"""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]

HEADERS = {
    "esp_err.h": "typedef int esp_err_t;\n#define ESP_OK 0\n#define ESP_ERR_NO_MEM 1\n#define ESP_ERR_NOT_SUPPORTED 2\n#define ESP_ERR_INVALID_ARG 3\n",
    "esp_log.h": "#define ESP_LOGI(tag, ...) ((void)(tag))\n",
    "esp_heap_caps.h": "#include <stddef.h>\n#define MALLOC_CAP_8BIT 1\nvoid *heap_caps_aligned_alloc(size_t, size_t, unsigned);\nvoid heap_caps_free(void *);\n",
    "esp_aec.h": """#include <stdint.h>
typedef struct { int unused; } aec_handle_t;
#define AEC_MODE_FD_HIGH_PERF 6
aec_handle_t *aec_create(int, int, int, int);
void aec_destroy(aec_handle_t *);
int aec_get_chunksize(aec_handle_t *);
void aec_process(const aec_handle_t *, int16_t *, int16_t *, int16_t *);
""",
}

HARNESS = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "aec_processor.h"
#include "esp_aec.h"
static aec_handle_t dsp;
static unsigned calls, creates, destroys;
static int16_t last_ref;
void *heap_caps_aligned_alloc(size_t a, size_t n, unsigned caps) {
    (void)caps; return aligned_alloc(a, n);
}
void heap_caps_free(void *p) { free(p); }
aec_handle_t *aec_create(int a, int b, int c, int d) {
    (void)a; (void)b; (void)c; (void)d; ++creates; return &dsp;
}
void aec_destroy(aec_handle_t *h) { (void)h; ++destroys; }
int aec_get_chunksize(aec_handle_t *h) { (void)h; return 512; }
void aec_process(const aec_handle_t *h, int16_t *mic, int16_t *ref, int16_t *out) {
    (void)h; ++calls; last_ref = ref[0]; memcpy(out, mic, 512 * sizeof(*out));
}
static void fill(int16_t *p, unsigned n, int16_t v) {
    for (unsigned i = 0; i < n; ++i) p[i] = v;
}
int main(void) {
    int16_t mic[1536], ref[1536], out[1536];
    fill(mic, 1536, 1234); fill(ref, 1536, 777);
    assert(aec_processor_init() == ESP_OK);
    assert(aec_processor_frame_samples() == 1536);
    assert(aec_processor_process_48k(mic, ref, out, 1536) == ESP_OK);
    assert(calls == 1 && last_ref == 777);
    for (unsigned i = 0; i < 1536; ++i) assert(out[i] == 1234);
    fill(ref, 1536, 0);
    assert(aec_processor_process_48k(mic, ref, out, 1536) == ESP_OK);
    assert(calls == 2 && last_ref == 0);
    for (unsigned i = 0; i < 1536; ++i) assert(out[i] == 1234);
    fill(out, 1536, -100);
    assert(aec_processor_process_48k(mic, ref, out, 960) == ESP_ERR_INVALID_ARG);
    assert(calls == 2 && out[0] == -100);
    assert(aec_processor_reset() == ESP_OK);
    assert(creates == 2 && destroys == 1);
    puts("PASS: complete AEC frames preserve mic with zero reference; no stale reference FIFO; DSP reset recreates state");
    return 0;
}
"""


def main():
    with tempfile.TemporaryDirectory(prefix="mosaico-aec-regression-") as d:
        directory = Path(d)
        for name, contents in HEADERS.items():
            path = directory / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(contents)
        source = directory / "harness.c"
        source.write_text(HARNESS)
        binary = directory / "aec_regression"
        subprocess.run([
            "cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-I", str(directory),
            "-I", str(ROOT / "main"), str(source),
            str(ROOT / "main/aec_processor.c"), "-o", str(binary),
        ], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
