"""Measure decoder variants on deterministic radio samples, never on a live feed."""
from collections import Counter
from pathlib import Path
from random import Random
from statistics import median
from subprocess import run, PIPE
from tempfile import TemporaryDirectory
import os
import re
import sys

# Locate the firmware independently of the launch directory.
here = Path(__file__).resolve().parent
fw = here.parents[1] / 'firmware/main'
# Keep each feature separate from the common early DF rejection optimization.
variants = {'stock': '', 'gate': '', 'cache': 'CACHE', 'air': 'AIR',
            '75': 'COUNT', '65': 'COUNT LEVEL=65', '55': 'COUNT LEVEL=55',
            'wide': 'WIDE', 'one': 'REPAIR', 'header': 'HEADER', 'ac': 'LEGACY',
            'two': 'REPAIR DOUBLE', 'fast': 'FAST', 'ties': 'TIES REPAIR FAST',
            'offset': 'WIDE OFFSET', 'mix': 'CACHE AIR FAST WIDE OFFSET HEADER REPAIR TIES',
            'max': 'CACHE AIR FAST WIDE OFFSET HEADER REPAIR TIES DOUBLE LEGACY'}


# Generate parity by polynomial long division, independently of the C decoder.
def frame(df, addr, seq):
    size = 14 if df >= 16 else 7
    data = bytearray(size)
    data[0] = df << 3 | (5 if df == 17 else 0)
    data[1:4] = addr.to_bytes(3, 'big') if df in (11, 17, 18) else seq.to_bytes(3, 'big')
    if size == 14:
        data[4] = 0x58
        data[8:11] = seq.to_bytes(3, 'big')
    remainder = int.from_bytes(data, 'big')
    for i in range(size * 8 - 1, 23, -1):
        if remainder >> i & 1:
            remainder ^= 0x1fff409 << (i - 24)
    data[-3:] = (remainder ^ (0 if df in (11, 17, 18) else addr)).to_bytes(3, 'big')
    return bytes(data)


# Integrate the transmitter's rectangular pulses into five-tick receiver bins.
def waveform(msg, phase, shift, amplitude, legacy=False):
    bins = [0] * 300
    if legacy:
        # Encode squawk 1234 (A1, B2, C1+C2, D4), with framing and no SPI.
        pulses = [87 * j for j in (0, 1, 2, 3, 10, 13, 14)]
        width, scale = 27, 25
    else:
        pulses = [0, 12, 42, 54]
        for j in range(len(msg) * 8):
            pulses.append(96 + j * 12 + shift + (0 if msg[j//8] & (128 >> (j%8)) else 6))
        width, scale = 6, 5
    for start in pulses:
        for t in range(start + phase, start + phase + width):
            bins[t//scale] += amplitude
    return [v // scale for v in bins]


# Keep one transmitter per slot and record its expected bytes before corruption.
def corpus(spacing):
    rng = Random(int(os.getenv('SEED', '412')))
    truth = {}
    addr = 0x40621d
    for i in range(64):
        truth['seed', i] = (17, 0x40001d + 256*i, [])
    for i in range(64):
        truth['collision', i] = (4, 0x40001d + 256*i, [])
    truth['seed', 64] = (17, addr, [])
    for kind in ('air0', 'air16', 'clean', 'df18', 'weak', 'timing', 'single', 'header', 'double', 'triple', 'unknown', 'ac'):
        for i in range(100):
            df = {'air0': 0, 'air16': 16, 'df18': 18, 'ac': -1}.get(kind, 17)
            errors = {'single': [32+i%80], 'header': [i%5], 'double': [32+i%40, 72+i%40],
                      'triple': [36, 65, 100], 'unknown': [70]}.get(kind, [])
            truth[kind, i] = (df, addr if kind != 'unknown' else 0xabc123, errors)
    # Protect existing formats, especially DF21, one bit from DF17.
    for df in (4, 5, 11, 20, 21):
        for i in range(20):
            truth['existing', df*100+i] = (df, addr, [])
    # Fill both quadratures with centered uniform noise, including guard blocks.
    n = (len(truth) + 1) * spacing + 262144
    iq = bytearray(rng.randbytes(n * 2).translate(bytes(123 + b%11 for b in range(256))))
    expected = []
    for seq, ((kind, i), (df, key, errors)) in enumerate(truth.items()):
        msg = frame(df, key, seq+1) if df >= 0 else bytes.fromhex('1234')
        damaged = bytearray(msg)
        for bit in errors:
            damaged[bit//8] ^= 128 >> (bit%8)
        offset = 65536 + seq * spacing
        phase = i % (25 if df < 0 else 5)
        shift = (5 if i%2 else -5) if kind == 'timing' else 0
        amplitude = 8 + i%15 if kind == 'weak' else 80
        for j, v in enumerate(waveform(damaged, phase, shift, amplitude, df < 0)):
            iq[2*(offset+j)] += v
        expected.append((kind, msg.hex()))
    return iq, expected


# Compare emitted bytes with the original transmissions, not the damaged input.
def report(name, expected, decoded, timing=''):
    remaining = Counter(decoded)
    counts = Counter()
    for group, msg in expected:
        if remaining[msg]:
            remaining[msg] -= 1
            counts[group] += 1
    print(name, *(counts[k] for k in dict.fromkeys(k for k, _ in expected)), sum(remaining.values()), timing, flush=True)


# Use an isolated file reader with no network interfaces or mounted receiver state.
def reference(iq, expected):
    cmd = ['docker','run','--pull','never','--rm','--network','none','--read-only','-i',
           '--entrypoint','readsb','ghcr.io/sdr-enthusiasts/docker-adsb-ultrafeeder:latest']
    run(cmd + ['--version'], check=True)
    for option in ('--no-fix', '--fix', '--aggressive'):
        p = run(cmd + ['--device-type','ifile','--iformat','UC8','--ifile','-',
                       '--raw','--modeac',option], input=iq, stdout=PIPE, stderr=PIPE)
        decoded = re.findall(r'\*([0-9a-f]+);', p.stdout.decode().lower())
        if not decoded or p.returncode not in (0, 1):
            raise RuntimeError((p.stdout[:200], p.stderr[-600:]))
        report(option, expected, decoded, f'exit={p.returncode}')
        print(p.stderr.decode()[-320:])


# Pin the input for both historical patches independently of the production tree.
BASELINE = '5dff91e80131b712d68794bb8c201a79a0f01217'


# Materialize matching historical sources and headers inside the isolated build.
def checkout_reference(directory, names=('modes.c', 'modes.h')):
    for name in names:
        # Resolve paths from the repository root even when invoked from another directory.
        data = run(['git', 'show', f'{BASELINE}:firmware/main/{name}'], cwd=here, stdout=PIPE, check=True)
        (directory/name).write_bytes(data.stdout)


# Apply the experiment to a temporary copy, leaving the deployed decoder untouched.
def bench(tmp):
    iq, expected = corpus(512)
    # Shift file-reader buffer boundaries with whole, centered CU8 samples.
    iq = bytes([128, 128]) * int(os.getenv('PAD_PAIRS', '0')) + iq
    # Repeat with only the noise guard to separate scanning cost from busy traffic.
    noise = iq[-262144:]
    print('variant', *dict.fromkeys(k for k, _ in expected), 'extra busy_ns idle_ns counters')
    if 'readsb' in sys.argv:
        reference(iq, expected)
    checkout_reference(tmp)
    source = tmp / 'variant.c'
    run(['patch', '-s', '-o', source, tmp/'modes.c', here/'variant.patch'], check=True)
    jobs = []
    for name, flags in variants.items():
        path = tmp/'modes.c' if name == 'stock' else source
        options = ['-O2', '-iquote', str(here), '-iquote', str(tmp), *['-D'+f for f in flags.split()]]
        run(['cc', *options, path, here/'replay.c', '-lm', '-o', tmp/name], check=True)
        p = run([tmp/name], input=iq, stdout=PIPE, stderr=PIPE, check=True)
        times = p.stderr.decode().split()
        idle = run([tmp/name], input=noise, stdout=PIPE, stderr=PIPE, check=True)
        if idle.stdout:
            print('Noise-only outputs:', idle.stdout[:100])
        report(name, expected, [line.split()[1] for line in p.stdout.decode().splitlines()],
               (median(map(float, times[-7:])), median(map(float, idle.stderr.split()[-7:])), *times[:-7]))
        # Use a fixed mount path even when the host directory contains spaces.
        args = ' '.join([*options, '-c', str(path)]).replace(str(here.parents[1]), '/src')
        jobs.append(f'riscv32-esp-elf-gcc -fstack-usage -mabi=ilp32f -march=rv32imafc_zicsr_zifencei_xesploop_xespv {args} -o /tmp/{name}.o')
    if 'p4' in sys.argv:
        root = here.parents[1]
        run(['docker','run','--pull','never','--rm','--network','none','-v',f'{root}:/src:ro','-w','/src',
             'espressif/idf:v5.5.4','sh','-ec','\n'.join(jobs + ['riscv32-esp-elf-size /tmp/*.o', 'grep -H . /tmp/*.su'])], check=True)


if __name__ == '__main__':
    with TemporaryDirectory(dir=here) as work:
        bench(Path(work))
