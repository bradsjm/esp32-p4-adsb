"""Diagnose fixed-zero overhead without changing the receiver or qualification controls."""
import csv
import os
import re
import sys
from hashlib import sha256
from pathlib import Path
from statistics import mean
from subprocess import check_output, run
from tempfile import TemporaryDirectory

import timing as t
from timing import replace, require

# Keep this diagnostic separate from the qualification builds.
OUTPUT = t.here / 'isolate-host.csv'
# Match the worker's include order and compiler.
CC = ['cc', '-iquote', t.fw, '-iquote', t.ROOT / 'components/autogain']
# Extend the original evidence format with the retained implementation names.
COLUMNS = t.KEYS + t.FIELDS + ['source', 'compiler', 'flags', 'seed', 'variant', 'aliases']


def variant(source: str, name: str) -> str:
    """Change only the selected boundaries in a generated fixed-zero translation unit."""
    require(source.count('fixed0_') == 2, 'Fixed prefix')
    source = source.replace('fixed0_', name + '_')
    if name in 'BD':
        # Copy ordinary bit slicing, leaving experimental slicing untouched.
        start = source.index('    // The shortest frame')
        loop = source[start:source.index('    return length;', start)]
        loop = replace(loop, '        if (header && bit == 4 && (msg[0] >> 3) == 1) length = 14;\n', '')
        source = replace(source, 'static inline __attribute__((always_inline)) unsigned attempt(',
                         'static unsigned attempt(')
        start = source.index('    // A retry may only recover')
        source = source[:start] + loop + '    return valid(s, msg, length, mask, option) ? length : 0;' + source[source.index('\n}', start):]
    if name in 'CD':
        for old, new in [(', bool weak)\n{', ')\n{'), ('weak ? power * 65 / 100 : ', ''),
                         ('&score, false)', '&score)'), ('&adjacent, weak)', '&adjacent)'),
                         ('    if (weak && (mask & MODES_WEAK)) phase = preamble(m, floor, &score, true);\n', '')]:
            source = replace(source, old, new)
    return source


def controls(main: Path) -> tuple[str, str]:
    """Compare relocatable code before linking, ignoring filenames and exported prefixes."""
    t.generate(main, True)
    # Keep relocation targets and relative branch distances, not listing addresses.
    implementations = {}
    aliases = ''
    for name in 'ABCD':
        (main / f'{name}.c').write_text(variant((main / 'fixed0.c').read_text(), name))
        run([*CC, '-O2', '-c', f'{name}.c'], cwd=main, check=True)
        listing = check_output(['objdump', '-dr', '-s', '-j', '.text', '-j', '.rodata', f'{name}.o'], cwd=main, text=True)
        code = listing[listing.index('Contents of section'):].replace(name + '_modes', 'fixed_modes')
        code = re.sub(r'^\s*[0-9a-f]+:', '', code, flags=re.M)
        aliases += implementations.setdefault(code, name)
        print(name, 'maps to', aliases[-1], 'calls', sorted(set(re.findall(r'\bbl\s+\w+ <(\w+)', code))))
    require(len(implementations) > 1, 'No distinct alternative')
    run([*CC, '-O2', '-c', 'stock.c'], cwd=main, check=True)
    return 'R' + ''.join(implementations.values()), aliases


def worker(main: Path, arms: str) -> None:
    """Reuse the real worker clocks and shadow meter, with no runtime option work."""
    # Only the reference uses historical private state.
    functions = [name + '_modes_feed' for name in arms[1:]]
    declarations = (main / 'arms.inc').read_text().split('extern __typeof__')[0]
    declarations += ''.join(f'extern __typeof__(modes_feed) {fn};\n' for fn in functions)
    declarations += 'static __typeof__(modes_feed) *const runners[] = {NULL,' + ','.join(functions) + '};\n'
    declarations += f'static const unsigned masks[{len(arms)}] = {{0}};\n'
    (main / 'arms.inc').write_text(declarations)
    # Remove the acquisition simulator, but keep gap and malformed input comparisons.
    host = t.HOST[:t.HOST.index('#define SIMULATE')] + '''#include "timing.inc"
static void simulate(uint8_t *iq) {
''' + t.HOST[t.HOST.index('    result_t base='):]
    host = replace(host, 'gain_init(); prepare_arms();', 'gain_init();')
    host = replace(host, 'r/2*12', 'r/2')
    host = replace(replace(host, t.SELECT, ''), t.COMMIT, '')
    # Keep the gap prefix in the same ordered output comparison as the split data.
    start = host.index('        // The gap prefix')
    host = host[:start] + '''        used=0; reference=!id;
#endif
        begin_pass(id); run_block(iq,1024); begin_pass(id);
''' + host[host.index('        unsigned seed=412;'):]
    host = replace(host, 'reference=!id || (id>3 && id%3==1);', 'reference=!id;')
    host = replace(host, 'if(!id || (id>3 && id%3==1)) base=row;', 'if(!id) base=row;')
    (main / 'host.c').write_text(host)
    # The historical and fixed paths never publish option credits.
    inc = replace((main / 'timing.inc').read_text(), 'ARMS = 37', f'ARMS = {len(arms)}')
    inc = replace(inc, 'final_arm = id && id % 3 == 0;', 'final_arm = false;')
    inc = replace(inc, '    timing_reset(replay.mask);', '')
    inc = replace(inc, '    modes_reset(&replay);', '    extern void A_modes_reset(modes_t *); A_modes_reset(&replay);')
    inc = replace(inc, '    if (final_arm && timing_minute() != (b >= 160)) return false;', '')
    inc = inc[:inc.index('    if (final_arm) {')] + inc[inc.index('    run_block(NULL, 0);'):]
    inc = replace(inc, '    else runners[arm](&replay, iq, pairs, capture_frame);', '''    else runners[arm](&replay, iq, pairs, capture_frame);
#ifdef VERIFY_OUTPUT
    assert(!row.candidates && !memcmp(&replay.credits, &(modes_counts_t){0}, sizeof(replay.credits)));
#endif''')
    (main / 'timing.inc').write_text(inc)


def check_round(rows: list[dict], number: int, arms: str) -> None:
    """Check rotation, event coverage and every arm against the reference."""
    require(len(rows) == len(arms), 'Missing arm')
    reference = next((r for r in rows if r['arm'] == 0), None)
    require(reference is not None, 'Missing reference')
    for j, row in enumerate(rows):
        position = len(arms)-1-j if number % 2 else j
        require(row['arm'] == (number//2 + position) % len(arms), 'Arm order')
        require(all(row[k] == reference[k] for k in ('normal', 'frames')), 'Changed output')
        require(not any(row[k] for k in ('published','repaired','candidates','rollover','minute160')), 'Option work')
        require(min(row[k] for k in ('gain147','gain293','publish256')) > 0, 'Missing event')
        for suffix in ('sum','p99','peak'):
            require(0 < row['decode_'+suffix] <= row['worker_'+suffix], 'Clock mismatch')


def measure(main: Path) -> None:
    """Run sanitizers first, then a single optimized measurement series."""
    arms, aliases = controls(main)
    worker(main, arms)
    # Keep the selected object files unchanged between inspection and measurement.
    units = ['stock', *arms[1:]]
    common = ['host.c', t.fw/'shadow.c', t.ROOT/'components/autogain/autogain.c']
    flags = ['-O1','-DVERIFY_OUTPUT','-fsanitize=address,undefined','-fno-sanitize-recover=all']
    compiler = check_output(['cc','--version'], text=True).splitlines()[0]
    digest = sha256()
    for path in sorted([*main.rglob('*.c'), *main.rglob('*.inc'), *main.rglob('*.h'),
                        *common[1:], t.fw/'modes.h', t.fw/'decoder_options.h', t.fw/'shadow.h',
                        t.ROOT/'components/autogain/autogain.h']):
        digest.update(path.read_bytes())
    results = []
    for rounds, options, extension in [(1, flags, '.c'), (30, ['-O2'], '.o')]:
        run([*CC, *options, *(name + extension for name in units), *common, '-lm','-o','bench'], cwd=main, check=True)
        build = sha256((main/'bench').read_bytes()).hexdigest()
        for corpus, data in t.inputs():
            capture = sha256(data).hexdigest()
            lines = check_output(['./bench', str(rounds)], cwd=main, input=data).decode().splitlines()
            require(len(lines) == rounds*len(arms), 'Missing rows')
            for number in range(rounds):
                batch = list(map(t.parse, lines[number*len(arms):(number+1)*len(arms)]))
                check_round(batch, number, arms)
                if rounds > 1:
                    results.extend([[build, corpus, capture, number, j, *row.values(), digest.hexdigest(),
                                     compiler, '-O2', 412, arms[row['arm']], aliases] for j,row in enumerate(batch)])
            print(corpus, rounds, 'rounds verified', flush=True)
    with OUTPUT.open('x') as stream:
        csv.writer(stream, lineterminator='\n').writerows([COLUMNS, *results])


def paired(rounds: list[dict], left: str, right: str, timer: str) -> list:
    """Return absolute mean, relative mean and tail bounds in microseconds and percent."""
    changes = []
    for batch in rounds:
        control, candidate = batch[left], batch[right]
        x, y = control[timer+'_sum'], candidate[timer+'_sum']
        changes.append(((y-x)/320000, 100*(y/x-1), (candidate[timer+'_p99']-control[timer+'_p99'])/1000))
    return [t.bounds([mean(values[i:i+2]) for i in range(0,30,2)], 1.761) for values in zip(*changes)]


def read_series() -> tuple[dict, str]:
    """Reject incomplete or mixed builds and compare checksums across all rounds."""
    with OUTPUT.open() as stream:
        reader = csv.DictReader(stream)
        require(reader.fieldnames == COLUMNS, 'Schema')
        data = list(reader)
    require(data, 'Empty diagnostic')
    aliases = data[0]['aliases']
    arms = 'R' + ''.join(dict.fromkeys(aliases))
    require(len(aliases)==4 and aliases[0]=='A' and set(aliases)<=set('ABCD'), 'Aliases')
    require(len(data)==120*len(arms), 'Incomplete series')
    series = {}
    offset = 0
    for corpus, raw in t.inputs():
        capture = sha256(raw).hexdigest()
        batches = []
        for number in range(30):
            batch = []
            for order in range(len(arms)):
                line = data[offset]
                offset += 1
                require(all(line[k]==data[0][k] for k in ('build','source','compiler','aliases')), 'Mixed builds')
                require(line['flags']=='-O2' and line['seed']=='412', 'Run conditions')
                require(line['boot']==corpus and line['capture']==capture, 'Capture')
                require((int(line['round']),int(line['order']))==(number,order), 'Row order')
                row = {key:int(line[key]) for key in t.FIELDS}
                require(0 <= row['arm'] < len(arms) and arms[row['arm']]==line['variant'], 'Variant')
                batch.append(row)
            check_round(batch,number,arms)
            batches.append({arms[r['arm']]:r for r in batch})
        require(len({(b['R']['normal'], b['R']['frames']) for b in batches})==1, 'Output drift')
        series[corpus] = batches
    print('Build', data[0]['build'], 'aliases ABCD ->', aliases)
    return series, aliases


def report() -> None:
    """Test baseline reproducibility before drawing any inference about alternatives."""
    series, aliases = read_series()
    reproduced = all(paired(series[name], 'R', 'A', 'worker')[1][0] > 1
                     for name in ('busy','damaged','collisions'))
    print('Baseline reproduced:', reproduced)
    comparisons = ['RA','RB','RC','RD','AB','AC','AD','BD','CD']
    mapping = dict(zip('RABCD', 'R'+aliases))
    for corpus, batches in series.items():
        print(corpus, 'maximum worker p99 (us)',max(r['worker_p99'] for b in batches for r in b.values())/1000)
        for pair in comparisons:
            left, right = map(mapping.get, pair)
            for timer in ('decode','worker'):
                intervals = paired(batches,left,right,timer)
                print(pair,timer,*(f'{center:+.3f} [{lo:.3f},{hi:.3f}]' for lo,center,hi in intervals))
    if not reproduced:
        print('Stop: original slowdown did not reproduce. Alternative differences are descriptive only.')
        return
    for name in 'BCD':
        verdict = 'pass'
        for batches in series.values():
            _, pct, tail = paired(batches,'R',mapping[name],'worker')
            peak = max(b[mapping[name]]['worker_p99'] for b in batches)/1000
            if pct[0]>1 or tail[0]>100 or peak>=3413.33:
                verdict = 'fail'
                break
            if pct[2]>1 or tail[2]>100:
                verdict = 'inconclusive'
        print(name, verdict)


if __name__ == '__main__':
    require(os.getenv('SEED','412')=='412', 'Use seed 412')
    require(sys.argv[1:] in ([], ['report']), 'Usage: isolate.py [report]')
    if not sys.argv[1:]:
        require(not OUTPUT.exists(), 'Refusing to replace evidence')
        with TemporaryDirectory(dir=t.ROOT/'.qualification') as directory:
            measure(Path(directory))
    report()
