#!/usr/bin/env python3
"""Check a desk run of controller-input.txt against the game's production pad reads."""
import argparse
import json
import re
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', type=Path)
    parser.add_argument('--runtime-bindings', type=Path, required=True)
    args = parser.parse_args()
    text = args.log.read_text()
    assert 'SDL controllers disabled; OpenXR owns port 0' in text
    assert 'Frame profile suggestions=22 result=0' in text
    assert 'profile=/interaction_profiles/valve/frame_controller_valve' in text
    assert 'desk check stopped' not in text
    assert '[xr] session ended' in text
    assert 'shutdown frames=' in text
    samples = {}
    current = None
    for line in text.splitlines():
        if match := re.search(r'injected sample=(\d+)', line):
            current = int(match[1])
            samples[current] = []
        if match := re.search(r'\[xr-pad\] game packet=\d+ buttons=([0-9a-f]+) analog=([0-9,]+) sticks=([-0-9,]+)', line):
            value = (int(match[1], 16), tuple(map(int, match[2].split(','))), tuple(map(int, match[3].split(','))))
            assert value[0] & 0x30 != 0x30, 'Start+Back reset leaked'
            if current is not None:
                samples[current].append(value)
    assert set(samples) == set(range(37)), 'missing injected samples'
    zero = (0, (0,) * 8, (0,) * 4)
    for n in range(6):
        analog = [0] * 8
        analog[n] = 255
        assert (0, tuple(analog), (0,) * 4) in samples[1 + n * 2], f'face/bumper {n}'
    for n, expected in enumerate((1, 2, 4, 8, 64, 128, 16)):
        assert (expected, (0,) * 8, (0,) * 4) in samples[13 + n * 2], f'digital control {n}'
    assert (0, (0, 0, 0, 0, 0, 0, 128, 255), (-32767, 32767, 16384, -16384)) in samples[27]
    assert zero in samples[28], 'focus loss did not reach neutral'
    assert all(value == zero for n in (29, 30) for value in samples[n]), 'held action rearmed without neutral'
    assert (0, (255, 0, 0, 0, 0, 0, 0, 0), (0,) * 4) in samples[31], 'new press did not rearm'
    assert any(value[0] == 32 or value[1][1] == 255 for value in samples[34]), 'View tap not routed'
    assert (16, (0,) * 8, (0,) * 4) in samples[35], 'Menu did not win chord'
    assert zero in samples[36], 'final state not neutral'
    bindings = json.loads(args.runtime_bindings.read_text())['bindings']['/actions/xbox_pad']
    haptics = {(entry['output'], entry['path']) for entry in bindings['haptics']}
    assert haptics == {('/actions/xbox_pad/out/left_haptic', '/user/hand/left/output/haptic'),
                       ('/actions/xbox_pad/out/right_haptic', '/user/hand/right/output/haptic')}
    assert len(bindings['sources']) == 20
    print('PASS: 37 samples, full Xbox map, focus rearming, Menu priority; 20 runtime input bindings and 2 haptic outputs')


if __name__ == '__main__':
    main()
