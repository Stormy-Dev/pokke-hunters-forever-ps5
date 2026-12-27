#!/usr/bin/env python3
"""Runs the motiontest program with frame interpolation on and checks the pictures it showed.

  check_interpolation.py [--renderer gl|vulkan] [--v1] <hb_motiontest> <motiontest.elf> <memstick dir> [fps ...]

The program moves its shapes a fixed step per 30 fps frame. At N times that rate there must be about N pictures per
frame, the shapes must move in equal steps from picture to picture (the in-between ones sit exactly on the line between
two flips), and the shape that never moves must not. Pictures that arrive late are dropped on purpose, so the checks
allow some of them to be missing on a slow machine. MHF_TEST_SLOW=1 (sanitizers, many times slower): how many come
and how even their steps are is not judged, only that every picture has its shapes and the still one stays.

With --renderer vulkan the Vulkan renderer draws (on lavapipe when no other Vulkan driver is named, see
VK_ICD_FILENAMES) and its pictures are dumped instead of the OpenGL renderer's: both at the window's 960x544.
motiontest3d draws the same motion in 3D; --v1 runs it with the first design of interpolation (MHF_INTERP_V1=1).
"""
import glob
import os
import pathlib
import re
import subprocess
import sys
import tempfile

FRAMES = 40
SCALE = 2  # the test window renders at twice the PSP resolution


def read_ppm(path):
    data = path.read_bytes()
    _, size, _, pixels = data.split(b"\n", 3)
    w, h = map(int, size.split())
    return w, h, pixels


def span(frame, color, psp_y, x_from=0, x_to=480):
    w, h, px = frame
    row = psp_y * SCALE * 544 // (272 * SCALE)
    xs = [x for x in range(x_from * SCALE, x_to * SCALE) if px[(row * w + x) * 3:(row * w + x) * 3 + 3] == color]
    return (min(xs), max(xs)) if xs else None


def run(runner, elf, memstick, fps, renderer, v1):
    with tempfile.TemporaryDirectory() as tmp:
        env = dict(os.environ, SDL_VIDEO_DRIVER="offscreen", MHF_FPS=str(fps), ASAN_OPTIONS="detect_leaks=0")
        if v1:
            env["MHF_INTERP_V1"] = "1"
        if renderer == "vulkan":
            env.update(MHF_RENDERER="vulkan", MHF_VK_DUMP=tmp, MHF_VK_DUMP_EVERY="1")
            lavapipe = sorted(glob.glob("/usr/share/vulkan/icd.d/lvp_icd*.json"))
            if "VK_ICD_FILENAMES" not in env and lavapipe:
                env["VK_ICD_FILENAMES"] = lavapipe[0]
            prefix = "vk_"
        else:
            env.update(MHF_GL_DUMP=tmp, MHF_GL_DUMP_EVERY="1")
            prefix = "gl_"
        result = subprocess.run([runner, elf, "--memstick", memstick, "--window"], env=env, capture_output=True,
                                text=True, timeout=180)
        if not re.search(r"motiontest\w*: done", result.stdout + result.stderr):
            return None, result.stderr[-500:]
        if renderer == "vulkan" and "[vulkan] renderer ready" not in result.stderr:
            return None, "the Vulkan renderer did not start: " + result.stderr[-500:]
        files = sorted(pathlib.Path(tmp).glob(prefix + "*.ppm"))[1:]  # the first picture is from before the game draws
        return [read_ppm(f) for f in files], ""


def check(frames, fps):
    k = fps // 30
    failures = []
    # In-between pictures are paced by the clock, and every one is written to disk by this test: a slow runner (the
    # sanitizers job) tops out at about 150 pictures however high the rate, so at 180 fps it measured 154, 157 and 158
    # where 160 was asked and the job failed at random; a busy Mac made 122 of 240. Half of the extra pictures up to two a
    # flip is enough to tell that there are any: how many a machine manages is its speed, where they sit is checked below.
    in_time = "MHF_TEST_SLOW" not in os.environ
    if in_time and len(frames) < int(FRAMES * min(1 + 0.5 * (k - 1), 2)):
        failures.append(f"x{k}: only {len(frames)} pictures for {FRAMES} frames")
    red = [span(f, b"\xff\x00\x00", 60) for f in frames]
    green = [span(f, b"\x00\xff\x00", 140) for f in frames]
    bar = [span(f, b"\xff\xff\xff", 256) for f in frames]
    if None in red[4:] or None in green[4:] or None in bar:
        failures.append(f"x{k}: a shape is missing from a picture")
        return failures
    full = 16.0  # dump pixels a flip moves the red sprite (8 PSP pixels at 2x)
    steps = [b[0] - a[0] for a, b in zip(red[4:], red[5:])]
    # Every step is a whole share of a flip's move (a dropped picture makes it a multiple), never backwards or beyond.
    good = [s for s in steps if 0 < s <= full + 1 and abs(round(s / (full / k)) * (full / k) - s) <= 1.0]
    if in_time and len(good) < 0.9 * len(steps):
        failures.append(f"x{k}: red sprite steps are not even: {steps}")
    gsteps = [a[0] - b[0] for a, b in zip(green[4:], green[5:])]
    ggood = [s for s in gsteps if 0 < s <= full + 1 and abs(round(s / (full / k)) * (full / k) - s) <= 1.0]
    if in_time and len(ggood) < 0.9 * len(gsteps):
        failures.append(f"x{k}: green sprite steps are not even: {gsteps}")
    if len(set(bar)) != 1:
        failures.append(f"x{k}: the static bar moved: {sorted(set(bar))}")
    return failures


def main() -> int:
    args = sys.argv[1:]
    renderer, v1 = "gl", False
    while args and args[0].startswith("--"):
        if args[0] == "--renderer" and len(args) >= 2:
            renderer = args[1]
            args = args[2:]
        elif args[0] == "--v1":
            v1 = True
            args = args[1:]
        else:
            print(f"unknown option {args[0]}")
            return 2
    runner, elf, memstick = args[0:3]
    rates = [int(a) for a in args[3:]] or [60]
    failures = []
    for fps in rates:
        frames, error = run(runner, elf, memstick, fps, renderer, v1)
        if frames is None:
            failures.append(f"{fps} fps: the program did not finish {error}")
            continue
        found = check(frames, fps)
        failures += found
        if not found:
            print(f"{fps} fps: {len(frames)} pictures, even steps")
    if failures:
        print("\n".join(failures))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
