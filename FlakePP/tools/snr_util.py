#!/usr/bin/env python3
"""snr_util.py — shared WAV/SNR/alignment math for Flake++ benchmarks."""
import wave
import numpy as np

LP_PASSES = 4
WARMUP = 64
LOSSLESS_DB = 120


def lowpass(x, passes=LP_PASSES):
    """Cascaded 5-tap moving average (first null at fs/5)."""
    kernel = np.ones(5) / 5.0
    for _ in range(passes):
        if len(x) < 5:
            return x
        y = x.copy()
        y[4:] = np.convolve(x, kernel, mode='valid')
        x = y
    return x


def read_wav(path):
    with wave.open(path, 'rb') as w:
        channels = w.getnchannels()
        sampwidth = w.getsampwidth()
        rate = w.getframerate()
        raw = w.readframes(w.getnframes())
    if sampwidth == 2:
        data = np.frombuffer(raw, dtype='<i2').astype(np.float64) / 32768.0
    elif sampwidth == 3:
        b = np.frombuffer(raw, dtype=np.uint8).reshape(-1, 3).astype(np.int32)
        v = b[:, 0] | (b[:, 1] << 8) | (b[:, 2] << 16)
        v = np.where(v & 0x800000, v - 0x1000000, v)
        data = v.astype(np.float64) / 8388608.0
    elif sampwidth == 4:
        data = np.frombuffer(raw, dtype='<i4').astype(np.float64) / 2147483648.0
    else:
        raise ValueError(f"{path}: unsupported sample width {sampwidth}")
    return data.reshape(-1, channels), rate


def align(original, decoded, shift=0):
    if shift > 0:
        decoded = decoded[shift:]
    elif shift < 0:
        original = original[-shift:]
    n = min(len(original), len(decoded))
    return original[:n], decoded[:n]


def find_shift(original, decoded, rate, max_lag_s=0.25, window_s=2.0):
    ref = original.mean(axis=1)
    dec = decoded.mean(axis=1)
    max_lag = int(max_lag_s * rate)
    n = min(len(ref), len(dec), int(window_s * rate))
    if n <= max_lag * 2:
        return 0
    ref = ref[:n] - ref[:n].mean()
    dec = dec[:n] - dec[:n].mean()
    if not np.any(ref) or not np.any(dec):
        return 0
    size = 1 << int(np.ceil(np.log2(2 * n)))
    corr = np.fft.irfft(np.conj(np.fft.rfft(ref, size)) * np.fft.rfft(dec, size),
                        size)
    lags = np.concatenate([np.arange(0, max_lag + 1),
                           np.arange(size - max_lag, size)])
    best = lags[int(np.argmax(corr[lags]))]
    return int(best if best <= max_lag else best - size)


def snr_metrics(original, decoded, shift=0):
    original, decoded = align(original, decoded, shift)
    channels = min(original.shape[1], decoded.shape[1])
    original = original[:, :channels]
    decoded = decoded[:, :channels]

    diff = original - decoded
    rms_o = float(np.sqrt(np.mean(original ** 2)))
    rms_d = float(np.sqrt(np.mean(diff ** 2)))
    snr_full = 20 * np.log10(rms_o / (rms_d + 1e-12))

    sig_a = err_a = 0.0
    for c in range(channels):
        ref = lowpass(original[:, c].copy())
        dec = lowpass(decoded[:, c].copy())
        e = ref[WARMUP:] - dec[WARMUP:]
        sig_a += float(np.sum(ref[WARMUP:] ** 2))
        err_a += float(np.sum(e ** 2))
    snr_audible = 10 * np.log10(sig_a / (err_a + 1e-12))

    return {
        'rms_orig_db': 20 * np.log10(rms_o + 1e-12),
        'rms_diff_db': 20 * np.log10(rms_d + 1e-12),
        'snr_full':    float(snr_full),
        'snr_audible': float(snr_audible),
        'lossless':    bool(snr_full > LOSSLESS_DB),
        'samples':     int(len(original)),
    }


# ---------------------------------------------------------------------------
# AcademiCodec-inspired quality metrics
# ---------------------------------------------------------------------------
# Standard neural-codec comparison metrics, adapted for PCM-vs-PCM.
# Both operate on the same aligned channels as snr_metrics().


def _frame_spectrum(x, n_fft):
    """Frame-wise log10-magnitude spectrum (Hann window)."""
    n = len(x)
    n_frames = max(1, n // (n_fft // 2))
    out = np.zeros((n_frames, n_fft // 2 + 1))
    win = np.hanning(n_fft)
    hop = n_fft // 2
    for i in range(n_frames):
        start = i * hop
        seg = x[start:start + n_fft]
        if len(seg) < n_fft:
            seg = np.pad(seg, (0, n_fft - len(seg)))
        out[i] = np.abs(np.fft.rfft(seg * win))
    return out


def lsd(original, decoded, shift=0, n_fft=2048, eps=1e-10):
    """Log-Spectral Distance (dB), averaged over frames and channels."""
    original, decoded = align(original, decoded, shift)
    channels = min(original.shape[1], decoded.shape[1])
    vals = []
    for c in range(channels):
        sr = np.log10(_frame_spectrum(original[:, c], n_fft) + eps)
        sd = np.log10(_frame_spectrum(decoded[:, c], n_fft) + eps)
        m = min(len(sr), len(sd))
        diff = sr[:m] - sd[:m]
        vals.append(float(np.mean(np.sqrt(np.mean(diff ** 2, axis=-1)))))
    return float(np.mean(vals)) * 20.0


def _dct_matrix(n):
    k = np.arange(n).reshape(-1, 1)
    i = np.arange(n)
    return np.cos(np.pi * k * (2 * i + 1) / (2 * n))


def mcd(original, decoded, shift=0, n_cepstra=13, n_fft=512, eps=1e-10):
    """Mel-Cepstral Distortion (dB), a standard neural-codec metric."""
    original, decoded = align(original, decoded, shift)
    channels = min(original.shape[1], decoded.shape[1])
    dct = _dct_matrix(n_fft)[:n_cepstra]
    vals = []
    for c in range(channels):
        sr = _frame_spectrum(original[:, c], n_fft)
        sd = _frame_spectrum(decoded[:, c], n_fft)
        m = min(len(sr), len(sd))
        log_sr = np.log10(sr[:m] + eps)
        log_sd = np.log10(sd[:m] + eps)
        cr = log_sr @ dct.T
        cd = log_sd @ dct.T
        diff = cr - cd
        vals.append(float(np.sqrt(2.0 * np.sum(diff ** 2, axis=-1).mean())))
    return float(np.mean(vals)) * 10.0 / np.log(10.0)
