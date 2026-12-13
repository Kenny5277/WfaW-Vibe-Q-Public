from array import array
from itertools import chain
from math import isfinite, sqrt
from pathlib import Path
import sys


def compare(reference_path, candidate_path):
    samples = 5 * 6 * 2 * 3 * 8000 * 2
    qualified = True
    with Path(reference_path).open('rb') as reference, Path(candidate_path).open('rb') as candidate:
        for kind, bound in [('f', 2e-6), ('d', 5e-10)]:
            a, b = array(kind), array(kind)
            a.fromfile(reference, samples)
            b.fromfile(candidate, samples)
            if not all(map(isfinite, chain(a, b))):
                raise ValueError('Nonfinite output')
            peak = power = reference_power = 0.
            changed = over = 0
            for x, y in zip(a, b, strict=True):
                delta = abs(x - y)
                peak = max(peak, delta)
                power += delta * delta
                reference_power += x * x
                changed += delta != 0.
                over += delta > bound
            print(f'{a.itemsize * 8}-bit: {samples} samples, {changed} changed, '
                  f'peak {peak:.9g}, RMS {sqrt(power / samples):.9g}, '
                  f'relative RMS {sqrt(power / reference_power):.9g}, {over} above {bound:g}')
            qualified &= over == 0
        if reference.read(1) or candidate.read(1):
            raise ValueError('Unexpected trailing data')
    return qualified


if __name__ == '__main__':
    sys.exit(0 if compare(*sys.argv[1:]) else 1)
