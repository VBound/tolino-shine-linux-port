#!/usr/bin/env python3
"""Extract the Tolino Shine (Netronix i.MX50) E Ink waveform from an eMMC dump.

The vendor U-Boot loads the waveform from the internal eMMC at byte offset
0x700000; a 16-byte NTX header precedes it at 0x6ffff0
(magic ff f5 af ff 78 56 34 12, little-endian payload size at offset 8).
The payload is the Freescale/E Ink waveform the i.MX EPDC driver expects
(imx/epdc_<panel>.fw).

usage: extract-ntx-waveform.py <emmc-dump.bin> <out.fw>
  e.g. dump with: dd if=/dev/mmcblkX of=emmc-head.bin bs=1M count=16
"""
import sys

NTX_MAGIC = bytes.fromhex("fff5afff78563412")
HDR, PAYLOAD = 0x6FFFF0, 0x700000


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    with open(sys.argv[1], "rb") as f:
        f.seek(HDR)
        hdr = f.read(16)
        if hdr[:8] != NTX_MAGIC:
            sys.exit("no NTX header at 0x6ffff0 - not a Tolino Shine eMMC dump?")
        size = int.from_bytes(hdr[8:12], "little")
        f.seek(PAYLOAD)
        wf = f.read(size)
    if len(wf) != size:
        sys.exit("dump too short")
    trc = wf[38]
    trt = list(wf[48:48 + trc + 2])
    if any(b <= a for a, b in zip(trt, trt[1:])):
        sys.exit("temperature table not monotonic - not a valid waveform: %s" % trt)
    with open(sys.argv[2], "wb") as f:
        f.write(wf)
    print("waveform: %d bytes, %d modes, %d temperature ranges, TRT %s"
          % (size, wf[37] + 1, trc + 1, trt))


if __name__ == "__main__":
    main()
