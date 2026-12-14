import argparse
import glob
import sys
import threading
import numpy as np
import serial
import sounddevice as sd

SYNC = b"\xAA\x55"
SAMPLE_RATE = 16000
HOP_SAMPLES = 160  # 10 ms


def find_nucleo_port() -> str:
    ports = sorted(glob.glob("/dev/cu.usbmodem*"))
    if not ports:
        raise RuntimeError("No /dev/cu.usbmodem* device found. Is the Nucleo plugged in?")
    return ports[0]


def rx_printer(ser: serial.Serial, stop_event: threading.Event) -> None:
    while not stop_event.is_set():
        line = ser.readline()
        if line:
            print(f"[STM32] {line.decode('utf-8', errors='replace').rstrip()}")


def main() -> None:
    parser = argparse.ArgumentParser(description="Stream Mac mic audio to STM32 over UART")
    parser.add_argument("--port", default=None, help="Serial port (default: auto-detect /dev/cu.usbmodem*)")
    parser.add_argument("--baud", type=int, default=460800, help="Baud rate (default: 460800)")
    parser.add_argument("--gain", type=float, default=4.0, help="Digital mic pre-gain before int8 quantization")
    args = parser.parse_args()

    port = args.port or find_nucleo_port()
    print(f"Opening {port} @ {args.baud} baud (16 kHz int8 PCM, 10 ms frames)...")

    ser = serial.Serial(port, args.baud, timeout=0.1)
    ser.write(b"\xDDI")
    stop_event = threading.Event()
    rx_thread = threading.Thread(target=rx_printer, args=(ser, stop_event), daemon=True)
    rx_thread.start()

    def audio_callback(indata: np.ndarray, frames: int, time_info, status) -> None:
        if status:
            print(f"[Audio] {status}", file=sys.stderr)
        scaled = np.clip(np.round(indata[:, 0] * 127.0 * args.gain), -128, 127).astype(np.int8)
        payload = scaled.tobytes()
        csum = 0
        for b in payload:
            csum ^= b
        ser.write(SYNC + payload + bytes([csum]))

    try:
        with sd.InputStream(
            samplerate=SAMPLE_RATE,
            channels=1,
            dtype="float32",
            blocksize=HOP_SAMPLES,
            callback=audio_callback,
        ):
            print("Streaming live mic audio... Speak into your Mac mic (Ctrl+C to stop).")
            while True:
                sd.sleep(200)
    except KeyboardInterrupt:
        print("\nStopping stream.")
    finally:
        stop_event.set()
        ser.close()


if __name__ == "__main__":
    main()