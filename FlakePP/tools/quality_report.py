#!/usr/bin/env python3
"""quality_report.py — markdown table + spectrogram grid for Flake++ benchmarks."""
import json
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from snr_util import find_shift, read_wav, snr_metrics   # noqa: E402


def measure(manifest, overrides):
    ref, ref_rate = read_wav(manifest['reference'])
    raw_bytes = manifest['raw_ref_bytes']
    rows = []

    for entry in manifest['codecs']:
        key, label = entry['key'], entry['label']
        try:
            dec, dec_rate = read_wav(entry['decoded'])
        except Exception as exc:  # noqa: BLE001
            print(f"warning: {label}: {exc}", file=sys.stderr)
            continue
        if dec_rate != ref_rate:
            print(f"warning: {label} rate {dec_rate} != {ref_rate}",
                  file=sys.stderr)
            continue
        shift, how = (overrides[key], "manual") if key in overrides else \
                     (find_shift(ref, dec, ref_rate), "auto")
        m = snr_metrics(ref, dec, shift)
        m.update(key=key, label=label, shift=shift, shift_how=how,
                 bitrate_kbps=entry['bitrate_kbps'],
                 encode_time_s=entry.get('encode_time_s', 0.0),
                 ratio=raw_bytes / entry['bytes'] if entry['bytes'] else 0.0,
                 decoded=entry['decoded'])
        rows.append(m)

    rows.sort(key=lambda r: (not r['lossless'], -r['snr_audible']))
    return ref, ref_rate, rows


def render_table(manifest, rows, skipped):
    out = ["# Flake++ codec benchmark\n"]
    out.append(f"Source: `{manifest['source']}`  ")
    out.append(f"Reference: `{manifest['reference']}` — "
               f"{manifest['rate']} Hz / {manifest['bits']}-bit / "
               f"{manifest['channels']} ch, {manifest['duration_s']:.2f}s, "
               f"{manifest['raw_ref_bytes']:,} raw PCM bytes\n")
    out.append("Every codec encodes the identical file; every SNR is "
               "measured against it. Per-codec decode latency is removed by "
               "cross-correlation before measuring.\n")
    out.append("**Read the audible-band SNR column** — full-band unfairly "
               "penalises lossy codecs that correctly discard content above "
               "hearing.\n")

    out.append("| Codec | Bitrate (kbps) | Ratio | Encode (s) | s/Msample | Lossless | SNR audible | SNR full |")
    out.append("|---|---:|---:|---:|---:|:---:|---:|---:|")
    for r in rows:
        loss = "**YES**" if r['lossless'] else "No"
        aud  = "∞ (bit-exact)" if r['lossless'] else f"{r['snr_audible']:.1f}"
        full = "∞ (bit-exact)" if r['lossless'] else f"{r['snr_full']:.1f}"
        enc_s = r.get('encode_time_s', 0.0)
        per_ms = enc_s / (manifest['duration_s'] * manifest['rate'] / 1e6) \
            if manifest['duration_s'] > 0 else 0.0
        out.append(f"| {r['label']} | {r['bitrate_kbps']:.0f} | {r['ratio']:.2f}× | "
                   f"{enc_s:.2f} | {per_ms:.3f} | {loss} | {aud} | {full} |")
    out.append("")

    if skipped:
        out.append("## Skipped\n")
        for s in skipped:
            out.append(f"- **{s['label']}** — {s['reason']}")
        out.append("")

    out.append("## Alignment applied\n")
    out.append("| Codec | Shift (samples) | Source |")
    out.append("|---|---:|---|")
    for r in rows:
        out.append(f"| {r['label']} | {r['shift']} | {r['shift_how']} |")
    out.append("")

    out.append("## Notes\n")
    out.append("- Lossless is declared at full-band SNR > 120 dB.")
    out.append("- Audible-band low-pass is the cascaded 5-tap MA "
               "(`snr_util.lowpass`, first null ~fs/5).")
    return "\n".join(out) + "\n"


def render_grid(ref, rate, rows, out_png):
    try:
        import matplotlib
        matplotlib.use('Agg')
        import matplotlib.pyplot as plt
    except ImportError:
        print("(matplotlib not installed — skipping spectrogram; "
              "`pip install matplotlib`)")
        return False

    panels = [("Reference", ref[:, 0])]
    for r in rows:
        dec, _ = read_wav(r['decoded'])
        panels.append((r['label'], dec[:, 0]))

    spec_kw = dict(Fs=rate, NFFT=2048, noverlap=1024)
    fig_probe = plt.figure()
    pxx, _, _, _ = plt.specgram(ref[:, 0], **spec_kw)
    plt.close(fig_probe)
    ref_db = 10 * np.log10(pxx + 1e-20)
    vmax = float(np.percentile(ref_db, 99.9))
    vmin = vmax - 100.0

    ncols = min(3, len(panels))
    nrows = (len(panels) + ncols - 1) // ncols
    fig, axes = plt.subplots(nrows, ncols,
                             figsize=(5.4 * ncols, 3.6 * nrows + 1.0),
                             squeeze=False)
    flat = [ax for row in axes for ax in row]
    im = None
    for ax, (title, sig) in zip(flat, panels):
        _, _, _, im = ax.specgram(sig, vmin=vmin, vmax=vmax, cmap='magma',
                                  **spec_kw)
        ax.set_ylim(0, rate / 2)
        ax.set_title(title, fontsize=10)
        ax.set_ylabel("Freq (Hz)")
        ax.set_xlabel("Time (s)")
    for ax in flat[len(panels):]:
        ax.axis('off')

    fig.suptitle("Flake++ vs FLAC — identical source, shared dB scale",
                 fontsize=14)
    fig.tight_layout(rect=(0, 0.14, 1, 0.95))
    if im is not None:
        cax = fig.add_axes((0.30, 0.075, 0.40, 0.015))
        cbar = fig.colorbar(im, cax=cax, orientation='horizontal')
        cbar.set_label("Power (dB, shared across panels)")
    fig.savefig(out_png, dpi=140)
    plt.close(fig)
    return True


def main():
    args = sys.argv[1:]
    if not args:
        print(__doc__)
        sys.exit(1)

    manifest_path = args[0]
    out_dir = "."
    no_plot = False
    overrides = {}
    i = 1
    while i < len(args):
        a = args[i]
        if a == '--out-dir':
            out_dir = args[i + 1]; i += 2
        elif a == '--no-plot':
            no_plot = True; i += 1
        elif a.startswith('--shift-'):
            overrides[a[len('--shift-'):]] = int(args[i + 1]); i += 2
        else:
            print(f"unknown argument: {a}"); sys.exit(1)

    with open(manifest_path) as f:
        manifest = json.load(f)

    ref, rate, rows = measure(manifest, overrides)
    if not rows:
        print("No measurable output.", file=sys.stderr)
        sys.exit(1)

    table = render_table(manifest, rows, manifest.get('skipped', []))
    print(table)
    with open(os.path.join(out_dir, "quality_results.md"), 'w') as f:
        f.write(table)
    print(f"Wrote {os.path.join(out_dir, 'quality_results.md')}")

    if not no_plot:
        png = os.path.join(out_dir, "quality_spectra.png")
        if render_grid(ref, rate, rows, png):
            print(f"Wrote {png}")


if __name__ == '__main__':
    main()
