#!/usr/bin/env python3
"""Extract the Sadistic Medicine mixed-mode disc from Alcohol MDF/MDS:

  * data track  -> 2048-byte ISO9660 image (Mode2/XA user data at +24)
  * audio tracks-> trackNN.wav (44.1 kHz stereo 16-bit, 2352 of each 2448)
  * full disc   -> 2352-byte BIN + CUE (MODE2/2352 data + AUDIO tracks),
                   mountable by cdemu / Daemon Tools / burnable

MDS track-block layout (validated against this dump; 80-byte blocks from
0x70, extra blocks 8 bytes each): mode@+0, subchannel@+1, adrctl@+2,
point(track#)@+4, extra_off@+0x0C, sector_size@+0x10, lba@+0x24,
file_offset@+0x28(Q); extra block = (gap, length) sectors.

Usage: python3 -I extract_disc.py <dir | image.mdf | image.mds> <outdir>
       (the .mdf and .mds must sit next to each other)
"""
import os
import struct
import sys
import wave

MSF = lambda s: "%02d:%02d:%02d" % (s // 4500, s // 75 % 60, s % 75)


def find_pair(path):
    """Accept a directory, a .mdf path or a .mds path; return (mdf, mds, stem)."""
    if os.path.isdir(path):
        src, stem = path, None
    elif os.path.isfile(path):
        src = os.path.dirname(path) or "."
        stem = os.path.basename(path).rsplit(".", 1)[0]
    else:
        sys.exit("no such file or directory: %s" % path)
    mdfs = sorted(f for f in os.listdir(src) if f.lower().endswith(".mdf"))
    mdss = sorted(f for f in os.listdir(src) if f.lower().endswith(".mds"))
    if stem:  # prefer the pair matching the given file's base name
        mdfs = [f for f in mdfs if f.rsplit(".", 1)[0] == stem] or mdfs
        mdss = [f for f in mdss if f.rsplit(".", 1)[0] == stem] or mdss
    if not mdfs or not mdss:
        sys.exit("need one .mdf and one .mds together in %s "
                 "(found %d .mdf, %d .mds)" % (src, len(mdfs), len(mdss)))
    if len(mdfs) > 1 or len(mdss) > 1:
        sys.exit("ambiguous: multiple .mdf/.mds in %s — pass one file path" % src)
    return (os.path.join(src, mdfs[0]), os.path.join(src, mdss[0]),
            mdfs[0].rsplit(".", 1)[0])


def parse_mds(mds_path):
    d = open(mds_path, "rb").read()
    assert d[:16] == b"MEDIA DESCRIPTOR", "not an MDS"
    tracks = []
    off = 0x70
    while off + 80 <= len(d):
        b = d[off:off + 80]
        point = b[4]
        if b[0] == 0 and b[2] == 0 and point == 0:
            break
        if 1 <= point <= 99:
            extra_off = struct.unpack_from("<I", b, 0x0C)[0]
            sec_size = struct.unpack_from("<H", b, 0x10)[0]
            lba = struct.unpack_from("<I", b, 0x24)[0]
            foff = struct.unpack_from("<Q", b, 0x28)[0]
            gap, length = struct.unpack_from("<II", d, extra_off)
            audio = (b[2] & 0x04) == 0
            tracks.append(dict(num=point, audio=audio, lba=lba, foff=foff,
                               gap=gap, length=length, sec_size=sec_size,
                               mode=b[0]))
        off += 80
    return tracks


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    mdf, mds, stem = find_pair(sys.argv[1])
    outdir = sys.argv[2]
    print(f"source: {mdf}\n       {mds}")
    tracks = parse_mds(mds)
    fsz = os.path.getsize(mdf)
    print(f"mdf: {fsz:,} bytes; {len(tracks)} tracks")

    data = [t for t in tracks if not t["audio"]]
    audio = [t for t in tracks if t["audio"]]
    assert len(data) == 1 and data[0]["num"] == 1
    stride = data[0]["sec_size"]
    assert stride == 2448, f"unexpected sector size {stride}"
    print(f"data track: LBA {data[0]['lba']}, {data[0]['length']} sectors, "
          f"file offset {data[0]['foff']:,}, mode 0x{data[0]['mode']:02X}")

    # sanity: every track region must fit the file exactly, back to back
    pos = data[0]["foff"]
    for t in tracks:
        assert t["foff"] == pos, f"track {t['num']}: offset {t['foff']} != {pos}"
        pos += t["length"] * stride
    assert pos == fsz, f"file size mismatch: {pos} != {fsz}"
    print("layout check: tracks are contiguous, file fully accounted for")

    os.makedirs(outdir, exist_ok=True)
    f = open(mdf, "rb")

    # ---- ISO (data track, 2048-byte logical sectors) --------------------
    iso_path = os.path.join(outdir, stem + "_data.iso")
    n = data[0]["length"]
    with open(iso_path, "wb") as out:
        done = 0
        while done < n:
            k = min(1024, n - done)
            f.seek(data[0]["foff"] + done * stride)
            raw = f.read(k * stride)
            out.write(b"".join(raw[i * stride + 24:i * stride + 24 + 2048]
                               for i in range(len(raw) // stride)))
            done += len(raw) // stride
    print(f"wrote {iso_path} ({os.path.getsize(iso_path):,} bytes)")

    # ---- audio WAVs + full 2352 BIN + CUE --------------------------------
    bin_path = os.path.join(outdir, stem + ".bin")
    cue_path = os.path.join(outdir, stem + ".cue")
    wavdir = os.path.join(outdir, "cdda")
    os.makedirs(wavdir, exist_ok=True)
    cue = [f'FILE "{stem}.bin" BINARY',
           "  TRACK 01 MODE2/2352",
           "    INDEX 01 00:00:00"]
    bin_sector = 0  # running position within the 2352-byte BIN
    with open(bin_path, "wb") as bout:
        # data track
        for done in range(0, data[0]["length"], 1024):
            k = min(1024, data[0]["length"] - done)
            f.seek(data[0]["foff"] + done * stride)
            raw = f.read(k * stride)
            bout.write(b"".join(raw[i * stride:i * stride + 2352]
                                for i in range(len(raw) // stride)))
        bin_sector += data[0]["length"]
        # audio tracks
        for t in audio:
            wav_path = os.path.join(wavdir, "track%02d.wav" % t["num"])
            with wave.open(wav_path, "wb") as w:
                w.setnchannels(2)
                w.setsampwidth(2)
                w.setframerate(44100)
                for done in range(0, t["length"], 1024):
                    k = min(1024, t["length"] - done)
                    f.seek(t["foff"] + done * stride)
                    raw = f.read(k * stride)
                    w.writeframesraw(b"".join(
                        raw[i * stride:i * stride + 2352]
                        for i in range(len(raw) // stride)))
                    bout.write(b"".join(raw[i * stride:i * stride + 2352]
                                        for i in range(len(raw) // stride)))
            bin_len = t["length"]
            print(f"track {t['num']:02d}: {t['length']:>6} sectors "
                  f"= {t['length'] / 75:6.1f}s  LBA {t['lba']}  "
                  f"gap {t['gap']}  -> track{t['num']:02d}.wav")
            cue.append(f"  TRACK {t['num']:02d} AUDIO")
            if t["gap"]:
                cue.append("    PREGAP " + MSF(t["gap"]))
            cue.append("    INDEX 01 " + MSF(bin_sector))
            bin_sector += bin_len
    open(cue_path, "w").write("\n".join(cue) + "\n")
    print(f"wrote {bin_path} ({os.path.getsize(bin_path):,} bytes)")
    print(f"wrote {cue_path}")
    print("\n".join(cue))


if __name__ == "__main__":
    main()
