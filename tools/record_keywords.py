import argparse
import collections
import glob
import os
import select
import struct
import sys
import termios
import threading
import time
import tty
import numpy as np
import serial
import sounddevice as sd

TX_SYNC = b"\xAA\x55"
MEL_SYNC = b"\xBB\x66"
STAT_SYNC = b"\xCC\x77"

SAMPLE_RATE = 16000
HOP_SAMPLES = 160
NUM_MELS = 16
CONTEXT_FRAMES = 48  # 480 ms window per keyword clip

LABELS = {
    "1": "yes",
    "2": "no",
    "3": "arm",
    "0": "_silence_",
}


def find_nucleo_port() -> str:
    ports = sorted(glob.glob("/dev/cu.usbmodem*"))
    if not ports:
        raise RuntimeError("No /dev/cu.usbmodem* device found.")
    return ports[0]


def xor_bytes(data: bytes) -> int:
    c = 0
    for b in data:
        c ^= b
    return c


class MelReceiver(threading.Thread):
    def __init__(self, ser: serial.Serial, dataset_dir: str) -> None:
        super().__init__(daemon=True)
        self.ser = ser
        self.dataset_dir = dataset_dir
        self.stop_event = threading.Event()
        self.ring: collections.deque[np.ndarray] = collections.deque(maxlen=CONTEXT_FRAMES)
        self.lock = threading.Lock()
        self.latest_mel = np.full(NUM_MELS, -128, dtype=np.int8)
        self.latest_stats = (0, 0, 0)  # (max_cycles, valid_frames, dropped_bytes)
        self.counts = {name: self._count_existing(name) for name in LABELS.values()}

    def _count_existing(self, label: str) -> int:
        folder = os.path.join(self.dataset_dir, label)
        if not os.path.isdir(folder):
            return 0
        return len([f for f in os.listdir(folder) if f.endswith(".npy")])

    def save_clip(self, label: str) -> str | None:
        with self.lock:
            if len(self.ring) < CONTEXT_FRAMES:
                return None
            clip = np.stack(list(self.ring), axis=0)  # Shape: (48, 16), dtype=int8
        folder = os.path.join(self.dataset_dir, label)
        os.makedirs(folder, exist_ok=True)
        path = os.path.join(folder, f"{int(time.time() * 1000)}.npy")
        np.save(path, clip)
        self.counts[label] = self.counts.get(label, 0) + 1
        return path

    def run(self) -> None:
        buf = bytearray()
        while not self.stop_event.is_set():
            chunk = self.ser.read(256)
            if chunk:
                buf.extend(chunk)

            while len(buf) >= 2:
                if buf[0] == 0xBB and buf[1] == 0x66:
                    if len(buf) < 19:
                        break
                    payload = bytes(buf[2:18])
                    if buf[18] == xor_bytes(payload):
                        vec = np.frombuffer(payload, dtype=np.int8).copy()
                        with self.lock:
                            self.ring.append(vec)
                            self.latest_mel = vec
                    del buf[:19]
                elif buf[0] == 0xCC and buf[1] == 0x77:
                    if len(buf) < 15:
                        break
                    payload = bytes(buf[2:14])
                    if buf[14] == xor_bytes(payload):
                        self.latest_stats = struct.unpack("<III", payload)
                    del buf[:15]
                else:
                    del buf[0]


def render_meter(mel: np.ndarray) -> str:
    blocks = " ▁▂▃▄▅▆▇█"
    chars = []
    for v in mel:
        norm = int(np.clip((int(v) + 128) * 8 // 256, 0, 8))
        chars.append(blocks[norm])
    return "".join(chars)


def main() -> None:
    parser = argparse.ArgumentParser(description="Live STM32 CMSIS-DSP Mel viewer & keyword recorder")
    parser.add_argument("--port", default=None)
    parser.add_argument("--baud", type=int, default=460800)
    parser.add_argument("--gain", type=float, default=2.5)
    parser.add_argument("--out", default="dataset")
    args = parser.parse_args()

    port = args.port or find_nucleo_port()
    ser = serial.Serial(port, args.baud, timeout=0.02)
    ser.write(b"\xDDR")
    rx = MelReceiver(ser, args.out)
    rx.start()

    def audio_cb(indata: np.ndarray, frames: int, time_info, status) -> None:
        scaled = np.clip(np.round(indata[:, 0] * 127.0 * args.gain), -128, 127).astype(np.int8)
        payload = scaled.tobytes()
        ser.write(TX_SYNC + payload + bytes([xor_bytes(payload)]))

    old_term = termios.tcgetattr(sys.stdin)
    last_saved_msg = "Press [1]=yes [2]=no [3]=arm [0]=_silence_ right after speaking | [q]=quit"

    try:
        tty.setcbreak(sys.stdin.fileno())
        with sd.InputStream(
            samplerate=SAMPLE_RATE,
            channels=1,
            dtype="float32",
            blocksize=HOP_SAMPLES,
            callback=audio_cb,
        ):
            while True:
                if select.select([sys.stdin], [], [], 0.0)[0]:
                    key = sys.stdin.read(1)
                    if key == "q":
                        break
                    if key in LABELS:
                        lbl = LABELS[key]
                        saved = rx.save_clip(lbl)
                        if saved:
                            last_saved_msg = f"Saved '{lbl}' ({rx.counts[lbl]} clips)"

                with rx.lock:
                    mel_copy = rx.latest_mel.copy()
                cycles, frames, drops = rx.latest_stats
                counts_str = " ".join(f"{k}:{v}" for k, v in rx.counts.items())
                bar = render_meter(mel_copy)
                sys.stdout.write(
                    f"\rMel:[{bar}] | DSP:{cycles:6d}/160000 cyc | drop:{drops} | {counts_str} | {last_saved_msg}   "
                )
                sys.stdout.flush()
                time.sleep(0.05)
    finally:
        termios.tcsetattr(sys.stdin, termios.TCSADRAIN, old_term)
        rx.stop_event.set()
        ser.close()
        print("\nRecorder closed.")


if __name__ == "__main__":
    main()