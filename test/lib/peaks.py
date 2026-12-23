#!/usr/bin/env python3
"""Check the peaks sent to an ECI sample buffer at 11,025 Hz.

At the native rate there is no resampler to limit the 32-bit signal.
A loud vowel can exceed either limit of a signed 16-bit sample. Wrapping
even one sample to the other side of zero makes an audible click.

Run with python3 test/lib/peaks.py <eci.dll or libeci.so>.
"""

import ctypes
import sys
from array import array

import langs

ENGLISH = 0x10000


def samples(dll, preset, speed, pitch, letter):
    voice = langs.Voice(dll, ENGLISH)
    try:
        # Annotated input, native synthesis rate. Start each letter on a
        # fresh voice so its samples are independent of earlier speech.
        for parameter, value in ((1, 1), (5, 1)):
            if dll.eciSetParam(voice.h, parameter, value) < 0:
                raise SystemExit("could not set ECI parameter %d" % parameter)
        voice.speak(f" `v{preset} `vs{speed} `vb{pitch} `vv100 `pp0 {letter}")
        return array("h", voice.said)
    finally:
        voice.close()


def main(path):
    dll = langs.LOADER(path)
    langs.declare(dll)
    dll.eciSetParam.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_int]

    # Include the adjacent in-range samples. Neither the voice level nor
    # the timing should change when a peak hits the limit.
    cases = [
        ((1, 75, 65, "o"), 14, [-25363, -32768, -32351]),
        ((3, 130, 100, "w"), 447, [30639] + [32767] * 8 + [30126]),
        ((1, 75, 98, "o"), 14, [529, 1895, 1061]),
    ]
    for args, offset, expected in cases:
        pcm = samples(dll, *args)
        got = list(pcm[offset:offset + len(expected)])
        if got != expected:
            raise SystemExit(f"{args} at sample {offset}: {got}, expected {expected}")
    print("ECI sample buffer holds both peak limits and the raised-pitch control")


if __name__ == "__main__":
    main(sys.argv[1])
