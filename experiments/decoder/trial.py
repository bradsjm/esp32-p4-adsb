"""Generate the isolated trial tree. Never upload, confirm or change a connected device."""
from shutil import copy2, copytree
from subprocess import run
from run import BASELINE, checkout_reference, fw, here, variants

# Refuse to overlay an existing bench or modify a production build.
project = here.parents[1] / '.qualification/bench'
project.mkdir(parents=True)
# Keep the historical worker and trial patch together with their original decoder.
main = project/'main'
main.mkdir()
# The baseline main component contains flat source files only.
names = run(['git', 'ls-tree', '--full-tree', '--name-only', BASELINE + ':firmware/main'], cwd=here,
            capture_output=True, text=True, check=True).stdout.splitlines()
checkout_reference(main, names)
for folder in ('components', 'managed_components'):
    copytree(fw.parent/folder, project/folder)
for name in ('CMakeLists.txt', 'dependencies.lock', 'partitions.csv', 'sdkconfig', 'sdkconfig.defaults'):
    copy2(fw.parent/name, project/name)
run(['patch', '--batch', '-p1', '-i', here/'trial.patch'], cwd=project, check=True)
# Generate one translation unit per variant so the hot loops have no runtime switches.
run(['patch', '-s', '-o', main/'variant.inc', main/'modes.c', here/'variant.patch'], check=True)
for name in ('features.h', 'trial.inc'):
    copy2(here/name, main/name)
# Keep the original decoder as the first entry in the same order as host runs.
sources, functions, setup, declarations = [], ['modes_feed'], [], []
for name, options in list(variants.items())[1:]:
    # Namespace all public symbols, including optional counters and initialization.
    prefix = 'v_' + name + '_'
    macros = [f'#define {symbol} {prefix}{symbol}' for symbol in
              ('modes_feed', 'modes_reset', 'prepare', 'floors', 'peaks', 'slices')]
    macros += ['#define ' + flag.replace('=', ' ') for flag in options.split()]
    filename = prefix + 'run.c'
    (main/filename).write_text('\n'.join(macros + ['#include "variant.inc"', '']))
    sources.append(filename)
    functions.append(prefix+'modes_feed')
    declarations.append(f'extern __typeof__(modes_feed) {functions[-1]};')
    if 'REPAIR' in options:
        declarations.append(f'extern void {prefix}prepare(void);')
        setup.append(f'    {prefix}prepare();')
(main/'trials.cmake').write_text('set(TRIAL_SOURCES ' + ' '.join(sources) + ')\n')
(main/'trials.inc').write_text('\n'.join(declarations + [
    'static __typeof__(modes_feed) *const runners[] = {' + ', '.join(functions) + '};',
    'static void prepare_tables(void) {', *setup, '}', '']))
print('Trial order:', *variants, 'then reverse')
