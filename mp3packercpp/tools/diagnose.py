#!/usr/bin/env python3
"""Diagnose MP3 stream parameter consistency."""
import sys

def read_frames(path):
    data = open(path, 'rb').read()
    pos = 0
    if data[:3] == b'ID3':
        size = ((data[6] & 0x7f) << 21) | ((data[7] & 0x7f) << 14) \
             | ((data[8] & 0x7f) << 7)  |  (data[9] & 0x7f)
        footer = (data[5] & 0x10) != 0
        pos = 10 + size + (10 if footer else 0)
        print(f"ID3v2: body={size}, footer={footer}, ends@{pos}")

    frames = []
    while pos + 4 <= len(data):
        if data[pos] != 0xFF or (data[pos+1] & 0xE0) != 0xE0:
            pos += 1
            continue
        w = int.from_bytes(data[pos:pos+4], 'big')
        if (w >> 21) & 0x7FF != 0x7FF:
            pos += 1
            continue
        ver = (w >> 19) & 0x3
        lay = (w >> 17) & 0x3
        bri = (w >> 12) & 0xF
        sri = (w >> 10) & 0x3
        pad = (w >> 9)  & 0x1
        mod = (w >> 6)  & 0x3
        crc = not ((w >> 16) & 0x1)
        # Match the C++ parser contract exactly: MPEG-1/2 only (ver 3/2),
        # Layer III only (lay == 1). MPEG-2.5 (ver 0) uses 11025/12000/8000 Hz
        # and Layer I/II a different frame formula — accepting them here
        # silently desynchronised every following frame.
        if ver not in (2, 3) or lay != 1 or bri in (0, 15) or sri == 3:
            pos += 1
            continue
        br = [0,32,40,48,56,64,80,96,112,128,160,192,224,256,320,0][bri] \
             if ver == 3 else \
             [0,8,16,24,32,40,48,56,64,80,96,112,128,144,160,0][bri]
        sr = [44100,48000,32000,0][sri] if ver == 3 else \
             [22050,24000,16000,0][sri]
        mult = 144 if ver == 3 else 72
        size = (mult * br * 1000) // sr + pad
        frames.append(dict(off=pos, ver=ver, lay=lay, br=br, sr=sr,
                           pad=pad, mod=mod, crc=crc, size=size))
        pos += size
    return frames

def analyze(frames):
    if not frames:
        print("No frames"); return
    print(f"\nParsed {len(frames)} frames")
    vs = sorted(set(f['ver'] for f in frames))
    ss = sorted(set(f['sr']  for f in frames))
    ms = sorted(set(f['mod'] for f in frames))
    bs = sorted(set(f['br']  for f in frames))
    cs = sorted(set(f['crc'] for f in frames))
    mode_name = {0:'Stereo', 1:'JointStereo', 2:'DualCh', 3:'Mono'}
    ver_name  = {3:'MPEG-1', 2:'MPEG-2', 0:'MPEG-2.5'}
    print(f"  versions    : {[ver_name.get(v,'?') for v in vs]}")
    print(f"  sample rates: {ss}")
    print(f"  modes       : {[mode_name[m] for m in ms]}")
    print(f"  bitrates    : {bs}")
    print(f"  has_crc     : {cs}")

    # Stereo <-> JointStereo <-> DualChannel is LEGAL MP3 (same
    # side-info layout); only Mono <-> multi-channel is inconsistent.
    mono_class = [(f['mod'] == 3) for f in frames]
    if len(vs) > 1 or len(ss) > 1 or len(set(mono_class)) > 1:
        print("\nFirst parameter change:")
        for i, f in enumerate(frames[1:], 1):
            p = frames[i-1]
            d = []
            if f['ver'] != p['ver']: d.append(f"ver {p['ver']}->{f['ver']}")
            if f['sr']  != p['sr']:  d.append(f"sr  {p['sr']}->{f['sr']}")
            if (f['mod'] == 3) != (p['mod'] == 3): d.append(
                f"mode {mode_name[p['mod']]}->{mode_name[f['mod']]}")
            if d:
                print(f"  frame #{i} @{f['off']}: {', '.join(d)}")
                break

if __name__ == '__main__':
    if len(sys.argv) < 2:
        sys.exit("usage: diagnose.py file.mp3")
    analyze(read_frames(sys.argv[1]))