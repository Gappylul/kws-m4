import glob
import math
import os
import numpy as np

CLASSES = ["_silence_", "yes", "no", "arm"]
INPUT_SIZE = 48 * 16  # 768
HIDDEN_SIZE = 64
NUM_CLASSES = len(CLASSES)


def load_dataset(dataset_dir: str) -> tuple[np.ndarray, np.ndarray]:
    xs, ys = [], []
    for idx, label in enumerate(CLASSES):
        files = sorted(glob.glob(os.path.join(dataset_dir, label, "*.npy")))
        if not files:
            raise RuntimeError(f"No .npy files found in {dataset_dir}/{label}")
        print(f"  {label:10s}: {len(files)} clips")
        for f in files:
            clip = np.load(f).astype(np.float32)  # (48, 16) in [-128, 127]
            xs.append(clip)
            ys.append(idx)
    return np.stack(xs, axis=0), np.array(ys, dtype=np.int64)


def augment_clips(x: np.ndarray, y: np.ndarray, rng: np.random.Generator) -> tuple[np.ndarray, np.ndarray]:
    aug_x, aug_y = [x], [y]
    for shift in (-6, -4, -2, -1, 1, 2, 3):
        shifted = np.empty_like(x)
        if shift > 0:
            shifted[:, :shift, :] = x[:, :1, :]
            shifted[:, shift:, :] = x[:, :-shift, :]
        else:
            s = -shift
            shifted[:, :-s, :] = x[:, s:, :]
            shifted[:, -s:, :] = x[:, -1:, :]
        noise = rng.normal(0.0, 2.0, size=shifted.shape).astype(np.float32)
        aug_x.append(np.clip(shifted + noise, -128.0, 127.0))
        aug_y.append(y)

    # Hard negatives: first 50 ms of "yes"/"arm" only (never penalize front-loaded "no")
    speech_clips = x[(y == 1) | (y == 3)]
    if len(speech_clips) > 0:
        onsets = speech_clips.copy()
        for i in range(len(onsets)):
            active = np.where(onsets[i, :, 1:11].mean(axis=1) > -45.0)[0]
            if len(active) > 0:
                cutoff = min(48, int(active[0]) + 5)
                onsets[i, cutoff:, :] = -128.0
        aug_x.append(onsets)
        aug_y.append(np.zeros(len(onsets), dtype=np.int64))

    return np.concatenate(aug_x, axis=0), np.concatenate(aug_y, axis=0)


def quantize_multiplier(real_multiplier: float) -> tuple[int, int]:
    if real_multiplier <= 0.0:
        return 0, 0
    mantissa, exponent = math.frexp(real_multiplier)
    q31 = int(round(mantissa * (1 << 31)))
    if q31 == (1 << 31):
        q31 //= 2
        exponent += 1
    return q31, exponent


def cmsis_nn_requantize(val: np.ndarray, multiplier: int, shift: int) -> np.ndarray:
    # Bit-exact simulation of CMSIS-NN arm_nn_requantize
    left_shift = max(shift, 0)
    right_shift = max(-shift, 0)
    v = val.astype(np.int64) * (1 << left_shift)
    nudge = np.where(v >= 0, 1 << 30, 1 - (1 << 30))
    ab = np.clip((v * multiplier + nudge) >> 31, -(1 << 31), (1 << 31) - 1)
    if right_shift > 0:
        rem_mask = (1 << right_shift) - 1
        rem = ab & rem_mask
        thresh = (rem_mask >> 1) + np.where(ab < 0, 1, 0)
        ab = (ab >> right_shift) + np.where(rem > thresh, 1, 0)
    return ab.astype(np.int32)


def main() -> None:
    print("Loading dataset...")
    x_raw, y_raw = load_dataset("dataset")

    rng = np.random.default_rng(42)
    perm = rng.permutation(len(x_raw))
    x_raw, y_raw = x_raw[perm], y_raw[perm]

    split = max(1, int(0.8 * len(x_raw)))
    x_tr_clips, y_tr_raw = x_raw[:split], y_raw[:split]
    x_va_clips, y_va = x_raw[split:], y_raw[split:]

    x_tr_aug, y_tr = augment_clips(x_tr_clips, y_tr_raw, rng)
    x_tr = x_tr_aug.reshape(-1, INPUT_SIZE) / 128.0
    x_va = x_va_clips.reshape(-1, INPUT_SIZE) / 128.0

    # Xavier-initialized 2-layer MLP
    w1 = rng.normal(0.0, np.sqrt(2.0 / INPUT_SIZE), size=(INPUT_SIZE, HIDDEN_SIZE)).astype(np.float32)
    b1 = np.zeros(HIDDEN_SIZE, dtype=np.float32)
    w2 = rng.normal(0.0, np.sqrt(2.0 / HIDDEN_SIZE), size=(HIDDEN_SIZE, NUM_CLASSES)).astype(np.float32)
    b2 = np.zeros(NUM_CLASSES, dtype=np.float32)

    m_w1, v_w1 = np.zeros_like(w1), np.zeros_like(w1)
    m_b1, v_b1 = np.zeros_like(b1), np.zeros_like(b1)
    m_w2, v_w2 = np.zeros_like(w2), np.zeros_like(w2)
    m_b2, v_b2 = np.zeros_like(b2), np.zeros_like(b2)

    epochs = 180
    batch_size = 32
    weight_decay = 1e-3
    step = 0

    for epoch in range(1, epochs + 1):
        lr = 2e-3 * 0.5 * (1.0 + math.cos(math.pi * epoch / epochs))
        idx = rng.permutation(len(x_tr))
        for start in range(0, len(x_tr), batch_size):
            batch = idx[start : start + batch_size]
            xb = x_tr[batch]
            yb = y_tr[batch]
            bsz = len(xb)

            # Forward
            z1 = xb @ w1 + b1
            h1 = np.maximum(0.0, z1)
            logits = h1 @ w2 + b2
            logits -= logits.max(axis=1, keepdims=True)
            exp_l = np.exp(logits)
            probs = exp_l / exp_l.sum(axis=1, keepdims=True)

            # Backward
            dlogits = probs
            dlogits[np.arange(bsz), yb] -= 1.0
            dlogits /= bsz

            dw2 = h1.T @ dlogits + weight_decay * w2
            db2 = dlogits.sum(axis=0)
            dh1 = dlogits @ w2.T
            dz1 = dh1 * (z1 > 0.0)
            dw1 = xb.T @ dz1 + weight_decay * w1
            db1 = dz1.sum(axis=0)

            step += 1
            for p, g, m, v in [
                (w1, dw1, m_w1, v_w1),
                (b1, db1, m_b1, v_b1),
                (w2, dw2, m_w2, v_w2),
                (b2, db2, m_b2, v_b2),
            ]:
                m[:] = 0.9 * m + 0.1 * g
                v[:] = 0.999 * v + 0.001 * (g * g)
                m_hat = m / (1.0 - 0.9**step)
                v_hat = v / (1.0 - 0.999**step)
                p -= lr * m_hat / (np.sqrt(v_hat) + 1e-8)

    float_preds = (np.maximum(0.0, x_va @ w1 + b1) @ w2 + b2).argmax(axis=1)
    float_acc = (float_preds == y_va).mean() * 100.0
    print(f"Validation Float32 Accuracy: {float_acc:.1f}% ({len(x_va)} clips)")

    # Symmetric INT8 Post-Training Quantization for CMSIS-NN arm_fully_connected_s8
    s_x = 1.0 / 128.0
    s_w1 = float(np.max(np.abs(w1))) / 127.0
    w1_q = np.clip(np.round(w1.T / s_w1), -127, 127).astype(np.int8)  # [64, 768]
    b1_q = np.round(b1 / (s_x * s_w1)).astype(np.int32)

    h1_cal = np.maximum(0.0, x_tr @ w1 + b1)
    s_h = max(float(np.percentile(h1_cal, 99.9)) / 127.0, 1e-5)
    fc1_mult, fc1_shift = quantize_multiplier((s_x * s_w1) / s_h)

    s_w2 = float(np.max(np.abs(w2))) / 127.0
    w2_q = np.clip(np.round(w2.T / s_w2), -127, 127).astype(np.int8)  # [4, 64]
    b2_q = np.round(b2 / (s_h * s_w2)).astype(np.int32)

    y_cal = h1_cal @ w2 + b2
    s_y = max(float(np.max(np.abs(y_cal))) / 120.0, 1e-5)
    fc2_mult, fc2_shift = quantize_multiplier((s_h * s_w2) / s_y)

    # Verify bit-exact INT8 CMSIS-NN forward pass on validation set
    x_va_q = x_va_clips.reshape(-1, INPUT_SIZE).astype(np.int32)
    acc1 = x_va_q @ w1_q.astype(np.int32).T + b1_q
    h1_q = np.clip(cmsis_nn_requantize(acc1, fc1_mult, fc1_shift), 0, 127)
    acc2 = h1_q @ w2_q.astype(np.int32).T + b2_q
    y_q = np.clip(cmsis_nn_requantize(acc2, fc2_mult, fc2_shift), -128, 127)
    int8_acc = (y_q.argmax(axis=1) == y_va).mean() * 100.0
    print(f"Validation INT8  Accuracy: {int8_acc:.1f}% (CMSIS-NN bit-exact)")

    os.makedirs("include", exist_ok=True)
    with open("include/kws_weights.hpp", "w") as f:
        f.write("#pragma once\n\n#include <array>\n#include <cstdint>\n\nnamespace kws_model {\n\n")
        f.write(f"constexpr int32_t kInputSize  = {INPUT_SIZE};\n")
        f.write(f"constexpr int32_t kHiddenSize = {HIDDEN_SIZE};\n")
        f.write(f"constexpr int32_t kNumClasses = {NUM_CLASSES};\n\n")
        names = ", ".join(f'"{c}"' for c in CLASSES)
        f.write(f"constexpr std::array<const char*, kNumClasses> kClassNames = {{{names}}};\n\n")
        f.write(f"constexpr int32_t kFc1Multiplier = {fc1_mult};\n")
        f.write(f"constexpr int32_t kFc1Shift      = {fc1_shift};\n")
        f.write(f"constexpr int32_t kFc2Multiplier = {fc2_mult};\n")
        f.write(f"constexpr int32_t kFc2Shift      = {fc2_shift};\n\n")

        def write_array(ctype: str, name: str, arr: np.ndarray) -> None:
            flat = arr.flatten().tolist()
            f.write(f"alignas(4) constexpr std::array<{ctype}, {len(flat)}> {name} = {{\n")
            for i in range(0, len(flat), 16):
                chunk = ", ".join(str(v) for v in flat[i : i + 16])
                f.write(f"    {chunk},\n")
            f.write("};\n\n")

        write_array("int8_t", "kFc1Weights", w1_q)
        write_array("int32_t", "kFc1Bias", b1_q)
        write_array("int8_t", "kFc2Weights", w2_q)
        write_array("int32_t", "kFc2Bias", b2_q)
        f.write("} // namespace kws_model\n")

    print("Exported quantized weights to include/kws_weights.hpp")


if __name__ == "__main__":
    main()