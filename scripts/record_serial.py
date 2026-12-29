from __future__ import annotations

import argparse
import sys
import time
from datetime import datetime, timezone
from pathlib import Path

try:
    import serial
    from serial.tools import list_ports
except ImportError as exc:
    raise SystemExit(
        "pyserial is required for hardware recording. Install with:\n"
        "    pip install pyserial"
    ) from exc


PROJECT_ROOT = Path(__file__).resolve().parents[1]
RAW_DATA_DIR = PROJECT_ROOT / "data" / "raw"

# 18-bit MAX30102 ADC diagnostics
MIN_FINGER_IR = 30_000
MAX_SAFE_IR = 250_000


def list_serial_ports() -> list:
    ports = list(list_ports.comports())
    if not ports:
        print("No serial ports detected. Check your Arduino USB cable.")
        return []
    print("Available serial ports:")
    for p in ports:
        print(f"  {p.device:<8} | {p.description} | {p.hwid}")
    return ports


def autodetect_arduino_port() -> str:
    ports = list(list_ports.comports())
    if not ports:
        raise SystemExit("No serial ports found. Plug in your Arduino UNO and retry.")

    keywords = ("arduino", "usbmodem", "wchusbserial", "ch340", "ch341", "cp210", "ftdi", "usb-serial", "usb serial")
    for p in ports:
        desc = f"{p.description} {p.manufacturer or ''} {p.hwid}".lower()
        if any(k in desc for k in keywords):
            return p.device

    if len(ports) == 1:
        return ports[0].device

    print("Could not uniquely auto-detect the Arduino port. Detected ports:")
    for p in ports:
        print(f"  {p.device:<8} | {p.description}")
    raise SystemExit("Please specify the port explicitly with --port COMx")


def parse_sample_line(line: str) -> tuple[int, int, int] | None:
    parts = line.split(",")
    if len(parts) != 3:
        return None
    try:
        return int(parts[0]), int(parts[1]), int(parts[2])
    except ValueError:
        return None


def record_trial(
    port: str,
    baud: int,
    trial_name: str,
    duration_s: float,
    warmup_s: float,
    output_path: Path,
) -> None:
    output_path.parent.mkdir(parents=True, exist_ok=True)
    print(f"Opening {port} @ {baud} baud (Arduino UNO will auto-reset)...")

    metadata_lines: list[str] = [
        f"# trial={trial_name}",
        f"# recorded_utc={datetime.now(timezone.utc).isoformat()}",
        f"# target_duration_s={duration_s}",
        f"# warmup_discarded_s={warmup_s}",
    ]
    rows: list[tuple[int, int, int]] = []

    with serial.Serial(port, baudrate=baud, timeout=1.0) as ser:
        # Allow Arduino UNO bootloader reset & sensor initialization
        time.sleep(2.0)
        ser.reset_input_buffer()

        print(
            f"Place your fingertip gently on the MAX30102.\n"
            f"Warming up for {warmup_s:.1f} s (stabilizing finger pressure)..."
        )
        t_open = time.monotonic()
        t_record_start: float | None = None
        last_status = t_open
        window_samples = 0

        try:
            while True:
                raw_bytes = ser.readline()
                now = time.monotonic()

                if not raw_bytes:
                    if now - t_open > 6.0 and not rows:
                        print("Warning: waiting for serial data... check firmware & baud rate.")
                    continue

                line = raw_bytes.decode("ascii", errors="ignore").strip()
                if not line:
                    continue

                if line.startswith("#"):
                    if "ERROR:" in line:
                        raise SystemExit(f"Hardware error from Arduino: {line}")
                    if line not in metadata_lines:
                        metadata_lines.append(line)
                    continue

                if line.lower().startswith("timestamp"):
                    continue

                parsed = parse_sample_line(line)
                if parsed is None:
                    continue

                ts_us, ir, red = parsed

                if now - t_open < warmup_s:
                    continue

                if t_record_start is None:
                    t_record_start = now
                    last_status = now
                    window_samples = 0
                    print(f"Recording '{trial_name}' for {duration_s:.0f} s... (Ctrl+C to stop early)")

                rows.append((ts_us, ir, red))
                window_samples += 1

                elapsed = now - t_record_start
                if now - last_status >= 1.0:
                    inst_fs = window_samples / max(now - last_status, 1e-6)
                    if ir < MIN_FINGER_IR:
                        status = "LOW IR (check finger contact)"
                    elif ir > MAX_SAFE_IR:
                        status = "NEAR SATURATION (lower LED_BRIGHTNESS)"
                    else:
                        status = "OK"
                    print(
                        f"  [{elapsed:5.1f}s / {duration_s:4.0f}s] "
                        f"n={len(rows):5d} | fs~{inst_fs:5.1f} Hz | "
                        f"IR={ir:7d} | RED={red:7d} | {status}"
                    )
                    last_status = now
                    window_samples = 0

                if elapsed >= duration_s:
                    break
        except KeyboardInterrupt:
            print("\nRecording stopped early by user.")

    if len(rows) < 50:
        raise SystemExit(f"Too few samples recorded ({len(rows)}). Check sensor wiring and retry.")

    # Compute empirical sampling rate from Arduino micros() timestamps
    # Handle rare 32-bit micros() wraparound (~71.6 minutes) safely
    ts0 = rows[0][0]
    dts_s = []
    for i in range(1, len(rows)):
        dt_us = (rows[i][0] - rows[i - 1][0]) & 0xFFFFFFFF
        dts_s.append(dt_us * 1e-6)
    mean_dt = sum(dts_s) / len(dts_s)
    empirical_fs = 1.0 / mean_dt if mean_dt > 0 else 0.0

    metadata_lines.append(f"# samples_recorded={len(rows)}")
    metadata_lines.append(f"# empirical_fs_hz={empirical_fs:.3f}")

    with output_path.open("w", encoding="utf-8", newline="\n") as f:
        for meta in metadata_lines:
            f.write(meta + "\n")
        f.write("timestamp_us,ir,red\n")
        for ts_us, ir, red in rows:
            rel_us = (ts_us - ts0) & 0xFFFFFFFF
            f.write(f"{rel_us},{ir},{red}\n")

    print("\nSaved recording successfully!")
    print(f"  File         : {output_path}")
    print(f"  Samples      : {len(rows)}")
    print(f"  Empirical fs : {empirical_fs:.2f} Hz")
    print(f"  Duration     : {(rows[-1][0] - ts0) * 1e-6:.2f} s")


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Record timestamped MAX30102 PPG CSV files from an Arduino UNO."
    )
    parser.add_argument("--list", action="store_true", help="List available serial ports and exit.")
    parser.add_argument("--port", type=str, default=None, help="Serial port (e.g., COM3). Auto-detected if omitted.")
    parser.add_argument("--baud", type=int, default=115200, help="Serial baud rate (default: 115200).")
    parser.add_argument(
        "--trial",
        type=str,
        default="resting",
        help="Trial label (recommended: resting, exercise, deep_breathing, motion_artifact).",
    )
    parser.add_argument("--duration", type=float, default=60.0, help="Recording duration in seconds (default: 60).")
    parser.add_argument("--warmup", type=float, default=3.0, help="Warm-up seconds discarded before logging (default: 3).")
    parser.add_argument("--out", type=Path, default=None, help="Optional custom output CSV path.")
    return parser


def main() -> None:
    parser = build_arg_parser()
    args = parser.parse_args()

    if args.list:
        list_serial_ports()
        sys.exit(0)

    port = args.port or autodetect_arduino_port()
    safe_trial = "".join(c if c.isalnum() or c in ("_", "-") else "_" for c in args.trial.strip().lower())
    out_path = args.out or (RAW_DATA_DIR / f"{safe_trial}.csv")
    record_trial(
        port=port,
        baud=args.baud,
        trial_name=safe_trial,
        duration_s=args.duration,
        warmup_s=args.warmup,
        output_path=out_path,
    )


if __name__ == "__main__":
    main()
