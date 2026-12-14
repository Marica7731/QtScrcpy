#!/usr/bin/env python3
"""Exercise the released camera-input CLI against a running Android AVD camera."""

import argparse
import base64
import json
import statistics
import struct
import subprocess
import sys
import time
import zlib
from pathlib import Path


PACKAGE = "org.qtscrcpy.cameraprobe"
ACTION_MARK = "org.qtscrcpy.cameraprobe.MARK"
SERIAL = "emulator-5554"
GRID_BYTES = 32 * 32


def run(command, timeout=30, check=True):
    result = subprocess.run(command, text=True, capture_output=True, timeout=timeout)
    if check and result.returncode != 0:
        raise RuntimeError(
            f"command failed ({result.returncode}): {command}\n"
            f"stdout:\n{result.stdout}\nstderr:\n{result.stderr}"
        )
    return result


def adb_device_ready(devices_output, serial=SERIAL):
    for line in devices_output.splitlines():
        fields = line.split()
        if len(fields) >= 2 and fields[0] == serial and fields[1] == "device":
            return True
    return False


def png_chunk(kind, data):
    return (
        struct.pack(">I", len(data))
        + kind
        + data
        + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)
    )


def write_solid_png(path, color, width=320, height=240):
    row = b"\x00" + bytes(color) * width
    raw = row * height
    data = (
        b"\x89PNG\r\n\x1a\n"
        + png_chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
        + png_chunk(b"IDAT", zlib.compress(raw, 9))
        + png_chunk(b"IEND", b"")
    )
    Path(path).write_bytes(data)


def probe_csv(adb):
    result = run(
        [adb, "-s", SERIAL, "shell", "run-as", PACKAGE, "cat", "files/camera-probe.csv"],
        timeout=20,
        check=False,
    )
    if result.returncode != 0:
        return []
    return parse_probe_rows(result.stdout)


def parse_probe_rows(text):
    rows = []
    for line in text.splitlines():
        fields = line.split(",")
        if not fields:
            continue
        kind = fields[0]
        if kind == "R" and len(fields) >= 5:
            rows.append(("R", fields[4], ",".join(fields[1:4])))
        elif kind in ("M", "F", "S") and len(fields) >= 3:
            rows.append((kind, fields[1], ",".join(fields[2:])))
        elif kind == "E" and len(fields) >= 2:
            rows.append((kind, "", ",".join(fields[1:])))
    return rows


def send_marker(adb, label):
    run([adb, "-s", SERIAL, "shell", "am", "broadcast", "-a", ACTION_MARK,
         "--es", "label", label], timeout=20)


def wait_for_probe(adb, timeout_seconds=90):
    deadline = time.monotonic() + timeout_seconds
    last_rows = []
    while time.monotonic() < deadline:
        last_rows = probe_csv(adb)
        has_ready = any(kind == "R" for kind, _, _ in last_rows)
        has_frames = sum(kind == "F" for kind, _, _ in last_rows)
        if has_ready and has_frames >= 10:
            return last_rows
        time.sleep(1)
    raise RuntimeError(f"Camera2 probe did not become ready. Last rows: {last_rows[-10:]}")


def phase_frames(rows, start_label, end_label):
    markers = {}
    for kind, label, timestamp in rows:
        if kind == "M":
            markers[label] = int(timestamp)
    if start_label not in markers or end_label not in markers:
        raise RuntimeError(f"missing probe markers: {start_label}, {end_label}; got {markers}")
    start = markers[start_label]
    end = markers[end_label]
    frames = []
    for kind, timestamp, encoded in rows:
        if kind != "F":
            continue
        frame_time = int(timestamp)
        if start <= frame_time <= end:
            frame = base64.b64decode(encoded)
            if len(frame) == GRID_BYTES:
                frames.append(frame)
    return frames


def median_frame(frames):
    return bytes(
        int(statistics.median(frame[index] for frame in frames))
        for index in range(GRID_BYTES)
    )


def scene_transitions(frames, threshold=8.0):
    """Count visible changes, ignoring the camera's small frame-to-frame noise."""
    if not frames:
        return 0
    reference = frames[0]
    transitions = 0
    for frame in frames[1:]:
        delta = sum(abs(a - b) for a, b in zip(reference, frame)) / GRID_BYTES
        if delta >= threshold:
            transitions += 1
            reference = frame
    return transitions


def mean_luma_difference(first, second):
    return sum(abs(a - b) for a, b in zip(first, second)) / GRID_BYTES


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--adb", required=True)
    parser.add_argument("--camera-cli", required=True)
    parser.add_argument("--sdk-root", required=True)
    parser.add_argument("--video", required=True)
    parser.add_argument("--probe-apk", required=True)
    parser.add_argument("--work-dir", required=True)
    parser.add_argument("--result", required=True)
    parser.add_argument("--emulator-log")
    args = parser.parse_args()

    adb = str(Path(args.adb).resolve())
    cli = str(Path(args.camera_cli).resolve())
    sdk = str(Path(args.sdk_root).resolve())
    video = str(Path(args.video).resolve())
    probe_apk = str(Path(args.probe_apk).resolve())
    work = Path(args.work_dir).resolve()
    work.mkdir(parents=True, exist_ok=True)
    result_path = Path(args.result).resolve()
    result = {"serial": SERIAL, "video": Path(video).name}
    cli_process = None

    try:
        devices = run([adb, "devices", "-l"], timeout=20).stdout
        if not adb_device_ready(devices):
            raise RuntimeError(f"AVD serial not ready: {devices}")
        qemu = run([adb, "-s", SERIAL, "shell", "getprop", "ro.kernel.qemu"], timeout=20).stdout.strip()
        if qemu != "1":
            raise RuntimeError(f"target is not an emulator (ro.kernel.qemu={qemu!r})")
        result["emulator_getprop"] = qemu

        macro = Path(sdk) / "emulator" / "resources" / "macros" / "Walk_to_image_room"
        if not macro.is_file():
            raise RuntimeError(f"emulator camera macro missing: {macro}")
        run([adb, "-s", SERIAL, "install", "-r", probe_apk], timeout=120)
        run([adb, "-s", SERIAL, "shell", "pm", "grant", PACKAGE,
             "android.permission.CAMERA"], timeout=30)

        macro_result = run([adb, "-s", SERIAL, "emu", "automation", "play", str(macro)], timeout=30)
        if "KO:" in (macro_result.stdout + macro_result.stderr):
            raise RuntimeError(f"camera positioning macro failed: {macro_result.stdout} {macro_result.stderr}")
        time.sleep(18)

        baseline_path = work / "camera-baseline.png"
        write_solid_png(baseline_path, (255, 0, 0))
        scene_result = run([adb, "-s", SERIAL, "emu", "virtualscene-image", "wall",
                            str(baseline_path)], timeout=30)
        if "KO:" in (scene_result.stdout + scene_result.stderr):
            raise RuntimeError(f"virtual scene baseline failed: {scene_result.stdout} {scene_result.stderr}")
        run([adb, "-s", SERIAL, "shell", "am", "force-stop", PACKAGE], timeout=20, check=False)
        run([adb, "-s", SERIAL, "shell", "am", "start", "-n",
             f"{PACKAGE}/.CameraProbeActivity"], timeout=30)
        wait_for_probe(adb)

        send_marker(adb, "baseline_start")
        time.sleep(5)
        send_marker(adb, "baseline_end")
        result["baseline_scene_response"] = scene_result.stdout.strip()

        cli_process = subprocess.Popen(
            [cli, "--serial", SERIAL, "--video", video, "--duration-ms", "50000",
             "--sdk-root", sdk],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        time.sleep(20)
        if cli_process.poll() is not None:
            stdout, stderr = cli_process.communicate()
            raise RuntimeError(f"camera CLI exited too early ({cli_process.returncode})\n{stdout}\n{stderr}")

        send_marker(adb, "video_start")
        time.sleep(7)
        send_marker(adb, "video_end")
        stdout, stderr = cli_process.communicate(timeout=35)
        result["camera_cli_exit_code"] = cli_process.returncode
        result["camera_cli_stdout"] = stdout[-3000:]
        result["camera_cli_stderr"] = stderr[-3000:]
        if cli_process.returncode != 0:
            raise RuntimeError(f"camera CLI failed ({cli_process.returncode})\n{stdout}\n{stderr}")
        if args.emulator_log:
            log = Path(args.emulator_log).read_text(encoding="utf-8", errors="replace")
            failed_loads = sum("loadPNG: Failed to open file" in line and "QtScrcpy-camera-scene-" in line
                               for line in log.splitlines())
            result["scene_png_load_failures"] = failed_loads
            if failed_loads:
                raise RuntimeError(f"emulator could not open {failed_loads} submitted scene PNGs")

        rows = probe_csv(adb)
        (work / "camera-probe.csv").write_text("\n".join(",".join(row) for row in rows) + "\n",
                                                 encoding="ascii")
        baseline = phase_frames(rows, "baseline_start", "baseline_end")
        video_frames = phase_frames(rows, "video_start", "video_end")
        if len(baseline) < 10 or len(video_frames) < 10:
            raise RuntimeError(f"too few Camera2 frames: baseline={len(baseline)}, video={len(video_frames)}")
        before = median_frame(baseline)
        # Compare each frame: a median of a moving scene can resemble the baseline
        # even when individual frames visibly change.
        frame_deltas = [mean_luma_difference(before, frame) for frame in video_frames]
        mean_abs_delta = statistics.median(frame_deltas)
        different_frames = sum(delta >= 8.0 for delta in frame_deltas)
        video_unique = len(set(video_frames))
        visible_transitions = scene_transitions(video_frames)
        result.update({
            "baseline_camera_frames": len(baseline),
            "video_camera_frames": len(video_frames),
            "video_distinct_camera_samples": video_unique,
            "video_visible_transitions": visible_transitions,
            "video_frames_different_from_baseline": different_frames,
            "mean_luma_delta_from_static_baseline": round(mean_abs_delta, 3),
        })
        if different_frames < max(10, len(video_frames) // 5):
            raise RuntimeError(f"camera feed did not visibly change with video (mean luma delta {mean_abs_delta:.3f})")
        if visible_transitions < 3:
            raise RuntimeError(f"camera feed did not show continuous video ({visible_transitions} visible transitions)")
        result["status"] = "passed"
        result_path.parent.mkdir(parents=True, exist_ok=True)
        result_path.write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
        print(json.dumps(result, indent=2))
        return 0
    except Exception as exc:
        result["status"] = "failed"
        result["error"] = str(exc)
        if cli_process is not None and cli_process.poll() is None:
            cli_process.kill()
            try:
                stdout, stderr = cli_process.communicate(timeout=10)
                result["camera_cli_stdout"] = stdout[-3000:]
                result["camera_cli_stderr"] = stderr[-3000:]
            except Exception:
                pass
        try:
            rows = probe_csv(adb)
            if rows:
                work.joinpath("camera-probe.csv").write_text(
                    "\n".join(",".join(row) for row in rows) + "\n", encoding="ascii")
        except Exception:
            pass
        result_path.parent.mkdir(parents=True, exist_ok=True)
        result_path.write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
        print(json.dumps(result, indent=2), file=sys.stderr)
        return 1
    finally:
        run([adb, "-s", SERIAL, "shell", "am", "force-stop", PACKAGE],
            timeout=20, check=False)


if __name__ == "__main__":
    sys.exit(main())
