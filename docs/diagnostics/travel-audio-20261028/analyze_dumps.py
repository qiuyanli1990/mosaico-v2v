#!/usr/bin/env python3
"""Summarize cloud RTC dumps and final ASR events without copying credentials.

PCM input is explicitly assumed to be Soniox input: S16LE, 16 kHz, mono.
Requires numpy. WAV files carry their own format.
"""
import argparse
import ast
import hashlib
import json
from pathlib import Path
import re
import wave

import numpy as np


def metrics(samples):
    x = samples.astype(np.float64)
    if not len(x):
        return {"samples": 0}
    return {
        "samples": len(x),
        "rms": round(float(np.sqrt(np.mean(x * x))), 4),
        "peak": int(np.max(np.abs(x))),
        "zero_percent": round(float(np.mean(x == 0) * 100), 5),
        "near_clip_percent_abs_ge_32700": round(float(np.mean(np.abs(x) >= 32700) * 100), 5),
    }


def analyze(root):
    task = json.loads((root / "task.json").read_text())
    # Whitelist the fields exported. task.json/ten.err contain credentials.
    result = {
        "task": root.name,
        "source_directory": str(root),
        "channel": task.get("taskLabels", {}).get("channel"),
        "start_unix_seconds": task.get("startTs"),
        "end_unix_seconds": task.get("endTs"),
        "files": [],
        "asr_finals": [],
        "tts_text_requests": [],
    }
    envelopes = {}
    for p in sorted([*root.glob("*.wav"), *root.glob("soniox_asr_in.pcm")]):
        if p.suffix == ".wav":
            with wave.open(str(p), "rb") as w:
                if w.getsampwidth() != 2:
                    raise ValueError(f"Expected S16 WAV: {p}")
                rate, channels = w.getframerate(), w.getnchannels()
                raw = w.readframes(w.getnframes())
        else:
            rate, channels = 16000, 1
            raw = p.read_bytes()
        x = np.frombuffer(raw, dtype="<i2")
        if "pre_send_proc" in p.name:
            direction = "cloud_TTS_to_device"
        elif "playback_before_mixed" in p.name:
            direction = "device_uplink_received_by_cloud"
        else:
            direction = "cloud_ASR_input"
        entry = {
            "filename": p.name,
            "sha256": hashlib.sha256(p.read_bytes()).hexdigest(),
            "direction": direction,
            "sample_rate": rate,
            "channels": channels,
            "seconds": len(x) / rate / channels,
            **metrics(x),
            "five_second_windows": [],
        }
        for start in range(0, int(entry["seconds"]), 5):
            entry["five_second_windows"].append({
                "start_seconds": start,
                **metrics(x[start * rate * channels:(start + 5) * rate * channels]),
            })
        result["files"].append(entry)
        if channels == 1 and p.suffix == ".wav":
            block = rate // 100
            trimmed = x[:len(x) // block * block].astype(np.float64)
            envelopes[direction] = np.log1p(np.sqrt(np.mean(trimmed.reshape(-1, block) ** 2, axis=1)))
    with (root / "ten.err").open(errors="replace") as log:
        for line_number, line in enumerate(log, 1):
            if "receive_audio_samples:" in line and "first_tts_pcm_utc" not in result:
                result["first_tts_pcm_utc"] = line.split(" ", 1)[0]
            for marker, target in [
                ("send_asr_result:", "asr_finals"),
                ("send_tts_text_input:", "tts_text_requests"),
            ]:
                if marker not in line:
                    continue
                try:
                    event = ast.literal_eval(line.split(marker, 1)[1].strip())
                except (ValueError, SyntaxError):
                    continue
                if target == "asr_finals" and not event.get("final"):
                    continue
                result[target].append({
                    "log_line": line_number,
                    "utc_time": line.split(" ", 1)[0],
                    **{k: event[k] for k in ["text", "start_ms", "duration_ms", "language"] if k in event},
                })
    sdk_log = root / "agorasdk.log"
    if sdk_log.exists():
        for line in sdk_log.read_text(errors="replace").splitlines():
            if "Create audio frame dump" in line and "playback_before_mixed" in line:
                match = re.match(r"\[([^\]]+)\]", line)
                if match:
                    result["cloud_uplink_dump_created_sdk_utc"] = match.group(1)
                break
    tx = envelopes.get("cloud_TTS_to_device")
    rx = envelopes.get("device_uplink_received_by_cloud")
    if tx is not None and rx is not None:
        # Envelope correlation supports an echo hypothesis; it cannot identify
        # the electrical vs. acoustic return path or substitute for raw Mic PCM.
        result["envelope_correlations"] = []
        for start, end in [(0, 12), (12, 25), (25, 38)]:
            template = tx[start * 100:end * 100]
            candidates = []
            if len(template) < 2 or np.std(template) == 0:
                continue
            for lag in range(-100, 1000):
                left = start * 100 + lag
                right = left + len(template)
                if left < 0 or right > len(rx):
                    continue
                other = rx[left:right]
                if np.std(other) == 0:
                    continue
                candidates.append((float(np.corrcoef(template, other)[0, 1]), lag))
            if candidates:
                correlation, lag = max(candidates)
                result["envelope_correlations"].append({
                    "tts_window_start_seconds": start,
                    "tts_window_end_seconds": end,
                    "rx_minus_tx_file_offset_seconds": lag / 100,
                    "correlation": round(correlation, 5),
                    "method": "10ms log1p RMS envelope; lag search -1 to +9.99 seconds",
                })
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("session_directories", type=Path, nargs="+")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    data = [analyze(root.resolve()) for root in args.session_directories]
    args.output.write_text(json.dumps(data, ensure_ascii=False, indent=2) + "\n")
    for session in data:
        print(session["task"], session["channel"])
        for item in session["files"]:
            print(item["direction"], f'{item["seconds"]:.2f}s',
                  f'RMS={item["rms"]:.2f}', f'zero={item["zero_percent"]:.3f}%')
        print("final ASR events:", len(session["asr_finals"]))


if __name__ == "__main__":
    main()
