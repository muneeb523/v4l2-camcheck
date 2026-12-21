# v4l2-camcheck

[![CI](https://github.com/muneeb523/v4l2-camcheck/actions/workflows/ci.yml/badge.svg)](https://github.com/muneeb523/v4l2-camcheck/actions/workflows/ci.yml)

A small command-line check for the moment a new camera sensor first produces
data on embedded Linux. It streams frames from a V4L2 capture node and tells
you, in one run, whether the link is healthy and whether the pixels make sense:

- **Frame timing:** median interval and frame rate, min and max interval.
- **Lost data:** dropped frames (from sequence numbers, or from timestamps when
  the driver does not fill them), frames flagged `V4L2_BUF_FLAG_ERROR`, frames
  shorter than `sizeimage`.
- **Raw statistics of the last frame**, per Bayer channel (R, Gr, Gb, B) or luma:
  mean, min, 1st and 99th percentile, max, and the share of clipped samples.
- **Warnings that point at a cause:** samples above the bit depth (MSB-aligned
  data or the wrong format), a constant frame, a Gr/Gb imbalance (wrong Bayer
  order), overexposure, a driver that changed the requested format.

Exit status is `0` (pass), `1` (error, for example no frames) or `2` (frames
arrived but a check failed), so it drops into bring-up scripts and CI.

It works on single- and multi-planar capture nodes (for example a Raspberry Pi
Unicam/CFE node or an NXP i.MX8M Plus ISI node), with no library beyond libc.

## Status

| Item | State |
|---|---|
| Unit tests (unpacking, Bayer mapping, statistics, bounds) | 37 checks pass in CI with gcc and clang under ASan and UBSan |
| Build | warning-free with `-Werror`: gcc and clang on x86_64, gcc cross to arm64 and armhf (CI); also built for musl with clang |
| Format codes | checked against the kernel's `videodev2.h` at compile time |
| `tools/raw2pnm.py` | tested on synthetic RAW10P and Y10 frames; smoke test in CI |
| End-to-end on the `vivid` virtual camera | runs in CI on every push (GitHub runner, kernel 7.0): YUYV, GREY, RGGB, RG10, RG12 and BA81 in single- and multi-planar mode, JSON output, and a forced-drop run that must fail. 16 of 16 pass |
| On a real sensor | not yet run |
| Yocto recipe | written for scarthgap, not yet built |

Example: 10-bit Bayer from `vivid` in multi-planar mode (CI run; per-frame
lines shortened). vivid draws 75 % colour bars, so every channel tops out at
767 of 1023 and nothing clips.

```text
$ camcheck -d /dev/video0 -f RG10 -s 640x480 -n 30
frame   0  seq      0  dt     0.000 ms    614400 bytes  (skipped)
frame   1  seq      1  dt   200.265 ms    614400 bytes  (skipped)
frame   2  seq      2  dt   200.018 ms    614400 bytes
...
frame  31  seq     31  dt   200.069 ms    614400 bytes

device   /dev/video0  (vivid, "vivid", platform:vivid-000)
format   RG10 SRGGB10  640x480  stride 1280  sizeimage 614400
frames   30 checked (2 skipped), 0 dropped, 0 error-flagged, 0 short
timing   median 200.002 ms (5.00 fps)  min 199.933  max 200.072 ms
stats    last frame, 10-bit (full scale 1023)
  chan       mean    min    p01    p99    max  clipped
  R        341.46      0      0    767    767    0.00%
  Gr       324.18      0      0    767    767    0.00%
  Gb       326.81      0      0    767    767    0.00%
  B        356.63      0      0    767    767    0.00%
result   PASS
```

## Build

```sh
make            # camcheck
make test       # unit tests, no camera needed
make CC=aarch64-linux-gnu-gcc   # cross build
```

Yocto: copy `yocto/recipes-multimedia/v4l2-camcheck` into your layer and add
`v4l2-camcheck` to `IMAGE_INSTALL`.

## Use

```sh
camcheck -l                                   # formats, sizes and frame rates
camcheck -d /dev/video0 -f pRAA -s 1920x1080  # 30 frames of packed RAW10
camcheck -f RG10 -s 1920x1080 -n 100 -m 0 -j  # JSON summary, fail on any drop
camcheck -f pRAA -s 1920x1080 -o frame.raw    # keep the last frame
tools/raw2pnm.py frame.raw -f pRAA -s 1920x1080 -p 2400 --auto   # view it
```

| Option | Meaning |
|---|---|
| `-d DEV` | capture node (default `/dev/video0`) |
| `-l` | list formats, sizes and frame rates |
| `-f FOURCC` | pixel format, e.g. `RG10`, `pRAA`, `GREY`, `YUYV` |
| `-s WxH` | frame size |
| `-n N` | frames to check (default 30) |
| `-k N` | frames to skip first while the sensor settles (default 2) |
| `-b N` | buffers to request (default 4) |
| `-t MS` | timeout per frame (default 2000 ms) |
| `-m N` | dropped frames allowed before FAIL (default 0) |
| `-o FILE` | save the last frame's raw bytes |
| `-j` | JSON summary |
| `-q` | no per-frame lines |

On media-controller pipelines, set the sensor and receiver pad formats with
`media-ctl` first; camcheck configures only the video node.

Statistics cover 8-bit Bayer, 10/12/16-bit Bayer (unpacked and MIPI CSI-2
packed), GREY, Y10, Y12, Y16, YUYV and UYVY. Other formats get the timing checks
only.

## What the results usually mean

| Result | Usual causes |
|---|---|
| No frame before the timeout | Sensor not streaming (its I2C writes failed), CSI-2 lane count or link frequency differs between sensor and receiver, a disabled media link. Look in `dmesg` for receiver errors. |
| `STREAMON` fails with `EPIPE` | Format or size differs across a media link (`media-ctl -p`). |
| Error-flagged or short frames | Signal integrity on the lanes, wrong data type, or a line length the receiver does not expect. |
| Dropped frames | Too few buffers, a slow consumer, or a receiver/ISP running out of bandwidth. |
| Samples above the bit depth | Data is MSB-aligned, or the chosen format does not match what the sensor sends. |
| Constant frame | Sensor outputs a fixed value; test pattern or streaming register not set. |
| Gr and Gb far apart on a grey scene | Wrong Bayer order, often after a flip or a crop offset change. |
| p01 well above zero with the lens covered | That is the black level (pedestal): subtract it before any colour work. |

## Camera bring-up checklist

1. **Power, reset, clock.** Rails come up in the order the sensor needs; reset is
   released; the input clock is the frequency the driver programs. A wrong input
   clock shifts every internal timing: no frames, or the wrong frame rate.
2. **I2C.** The sensor answers at its address and the driver reads the chip ID
   at probe (`dmesg`). If SCL or SDA sits low only while the module is
   connected, it is hardware: connector pinout, pull-ups or module supply. Check
   the idle level of both lines with a meter or scope before touching software.
3. **Device tree endpoints.** `data-lanes` count and order match the board on
   both ends of the link; `link-frequencies` holds a value the sensor driver
   supports; the endpoint sits on the receiver port that is routed.
4. **Bandwidth.** Per lane: width x height x fps x bits per pixel, plus
   blanking, divided by the lane count. It must stay under the receiver's
   per-lane limit in the SoC reference manual. If not: lower the frame rate,
   bin, or use more lanes.
5. **Media graph.** `media-ctl -p`: links enabled, the same bus format and size
   on both ends of each link.
6. **First frames.** `camcheck -l`, then `camcheck` in a raw format. Use the
   table above for anything that is not a PASS.
7. **Image sanity.** Lens covered: p01 and the mean give the black level. Bright
   light: clipping appears. Grey card: Gr close to Gb. View a frame with
   `raw2pnm.py`; swapped colours mean the wrong Bayer order.

## Testing without a camera

```sh
sudo CAMCHECK=./camcheck sh scripts/vivid-test.sh
```

Loads the kernel's virtual camera (`vivid`) in single- and multi-planar mode,
runs camcheck on each format it offers, checks the JSON output and, with
`v4l2-ctl` installed, makes vivid drop frames to confirm camcheck fails.

## License

MIT. See [LICENSE](LICENSE).
