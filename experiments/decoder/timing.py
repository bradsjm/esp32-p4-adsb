"""Measure runtime selection and accounting on paired inputs, never on a live feed.

The old benchmark stops before publication and cannot detect overhead in the worker.
Reject unmatched outputs, absent periodic work and incomplete trials before inference.
"""
from pathlib import Path
from subprocess import run, PIPE
from tempfile import TemporaryDirectory
from shutil import copy2, copytree
from statistics import mean, stdev
from hashlib import sha256
import csv
import json
import math
import os
import sys
import time
import urllib.request as http
from run import here, fw, checkout_reference, corpus

# The same order identifies arms in C, captures and reports.
MASKS = [0, 1, 2, 4, 8, 16, 32, 80, 128, 7, 55, 255]
ROOT = here.parents[1]
PROJECT = ROOT/'.qualification/timing'
FIELDS = 'arm normal repaired frames candidates published rollover stack gain147 minute160 publish256 gain293 decode_sum decode_p99 decode_peak decode_late worker_sum worker_p99 worker_peak worker_late'.split()
KEYS = 'build boot capture round order'.split()
BASE = 'a2506d010c7d1c8b03895c513f0defb0df7a385f5b198dcfce2e1ce260a20f87'
URL = 'http://10.10.20.201'


# Fail closed on source drift or a missing measurement.
def require(ok, reason):
    if not ok:
        raise RuntimeError(reason)


# Apply only exact, unique instrumentation anchors to a private tree.
def replace(text, old, new):
    require(text.count(old) == 1, old)
    return text.replace(old, new)


# Give the historical decoder its own private state and header, not a struct cast.
def generate(main, host):
    ref = main/'reference'
    ref.mkdir()
    checkout_reference(ref)
    (main/'stock.c').write_text('''#define modes_feed original_feed
#define modes_reset original_reset
#include "reference/modes.c"
static modes_t original;
void stock_reset(void) { original_reset(&original); }
void stock_feed(const uint8_t *data, size_t n, modes_emit_t emit) { original_feed(&original, data, n, emit); }
''')
    sources = ['stock.c']
    declarations = ['void stock_reset(void);', 'void stock_feed(const uint8_t *, size_t, modes_emit_t);']
    runners, init, masks = ['NULL'], [], [0]
    source = (fw/'modes.c').read_text()
    start = source.index('    // Each successful path')
    end = source.index('\n}', start)
    hook = '    extern void timing_experimental(const uint8_t *, unsigned);\n    if (option >= MODES_ONE) timing_experimental(msg, length);\n'
    # Both groups retain experimental bytes. Only final arms attribute credits.
    (main/'modes.c').write_text(source[:start]+hook+source[start:])
    control = source[:start] + hook + source[end:]
    for mask in [None, *MASKS]:
        prefix = 'runtime' if mask is None else f'fixed{mask}'
        name = prefix+'.c'
        symbols = ['modes_prepare', 'modes_feed', 'modes_reset']
        defines = ''.join(f'#define {s} {prefix}_{s}\n' for s in symbols)
        code = control
        if mask is not None:
            # Keep the literal visible on both sides of the noinline candidate boundary.
            code = replace(code,'const unsigned mask = s->mask;',f'const unsigned mask = {mask}u;')
            code = replace(code,'candidate_impl(s, m, floor, emit, mask);',
                           f'candidate_impl(s, m, floor, emit, {mask}u);')
        (main/name).write_text(defines + code)
        sources.append(name)
        declarations += [f'extern __typeof__(modes_feed) {prefix}_modes_feed;', f'void {prefix}_modes_prepare(void);']
        init.append(f'{prefix}_modes_prepare();')
        if mask is not None:
            runners.extend([prefix+'_modes_feed', 'runtime_modes_feed', 'modes_feed'])
            masks.extend([mask]*3)
    (main/'arms.inc').write_text('\n'.join(declarations + [
        'static __typeof__(modes_feed) *const runners[] = {'+', '.join(runners)+'};',
        'static const unsigned masks[] = {'+', '.join(map(str,masks))+'};',
        'static void prepare_arms(void) { modes_prepare(); '+' '.join(init)+' }']))
    copy2(here/'timing.inc', main/'timing.inc')
    # Reset in the same translation unit as the private publication state.
    code = (fw/'decoder_options.c').read_text()
    if host:
        code = code[:code.index('#include "settings.h"')] + '''#define portMUX_TYPE int
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(l) ((void)(l))
#define portEXIT_CRITICAL(l) ((void)(l))
''' + code[code.index('// Tag each slot'):code.index('// Distinguish a missing key')] + code[code.index('bool decoder_options_apply'):]
    (main/'decoder_options.c').write_text(code + '''
#include <string.h>
void timing_reset(unsigned mask) {
    portENTER_CRITICAL(&lock);
    requested = mask;
    generation = last_minute = 0;
    session = (decoder_window_t){0};
    memset(buckets, 0, sizeof(buckets));
    portEXIT_CRITICAL(&lock);
}
unsigned timing_minute(void) { return last_minute; }
''')
    return sources


# Compile the host and P4 accounting branches with the same synthetic minute boundary.
SELECT = '''if (arm && arm % 3 != 1) replay.mask = decoder_options_requested();
    if (final_arm) {
        replay.credits = (modes_counts_t){0};
    }'''
COMMIT = '''if (final_arm) {
            bucket_time = 60000000LL + ((int)index_in_pass - 159) * 3413;
            decoder_options_commit_block(&replay, broadcasts, bucket_time);
        }'''

# Time the real host decoder, shadow meter and ledger without emulating FreeRTOS scheduling.
HOST = '''#include "decoder_options.h"
#include "shadow.h"
#include <time.h>
#include <string.h>
static unsigned broadcasts;
static volatile unsigned published_mean;
static void count_frame(const uint8_t *msg, size_t n, uint64_t ticks, uint8_t signal) {
    shadow_frame(msg, signal);
    broadcasts += msg[0] >> 3 == 17 || msg[0] >> 3 == 18;
}
#include <assert.h>
// Check complete ordered records in the sanitizer binary only.
#ifdef VERIFY_OUTPUT
static unsigned char records[2097152];
static size_t used, expected;
static bool reference;
static void verify_event(const uint8_t *msg,size_t n,uint64_t ticks,uint8_t signal,bool local) {
    uint8_t record[25]={n,signal,local};
    memcpy(record+3,&ticks,8);
    memcpy(record+11,msg,n);
    assert(used+sizeof(record)<=sizeof(records));
    if (reference) memcpy(records+used,record,sizeof(record));
    else assert(!memcmp(records+used,record,sizeof(record)));
    used+=sizeof(record);
}
#endif
#define SIMULATE
#define BLOCK_BYTES 16384
static bool fail_alloc;
#define heap_caps_malloc(n,cap) (fail_alloc ? NULL : malloc(n))
#define esp_rom_crc32_le(seed,data,size) ((seed)+1u)
#include "timing.inc"
// Exercise schedule, allocation and gap handling before collecting measurements.
static void simulate(uint8_t *iq) {
    bool reset,warm;
    fail_alloc=true; timing_init(); assert(completed==-1);
    fail_alloc=false; completed=0; timing_init();
    progress=SKIP; assert(!select_block(iq,true,&reset,&warm)&&completed==-2);
    progress=completed=0;
    for(unsigned p=0;p<25616;p++) {
        const uint8_t *data=select_block(iq,false,&reset,&warm);
        if(p<1344) { assert(!data); continue; }
        unsigned pass=(p-1344)/328,pos=(p-1344)%328;
        assert(data && reset==(pos==0||pos==8) && warm==(pos<8));
        assert(arm==(320+(pass<37?pass:73-pass))%37);
        assert(index_in_pass==(warm?pos:pos-8));
        if(pos==327) completed++;
    }
    assert(completed==74 && !select_block(iq,false,&reset,&warm));
    free(rows);free(samples);
    begin_pass(3);index_in_pass=0;
    assert(!record_block(2,1,false,false));
    assert(!record_block(1,2,true,false));
    index_in_pass=159;assert(!record_block(1,2,false,false));
    index_in_pass=255;assert(!record_block(1,2,false,false));
    result_t base={0};
    for(unsigned id=0;id<ARMS;id++) {
#ifdef VERIFY_OUTPUT
        // The gap prefix can emit records; keep them outside the reference buffer.
        used=sizeof(records)/2; reference=true;
#endif
        begin_pass(id); run_block(iq,1024); begin_pass(id);
#ifdef VERIFY_OUTPUT
        used=0; reference=!id || (id>3 && id%3==1);
#endif
        unsigned seed=412;
        for(unsigned pos=0;pos<131072;) {
            unsigned n=1+(seed=1664525u*seed+1013904223u)%2048;
            if(n>131072-pos)n=131072-pos;
            run_block(iq+2*pos,n);pos+=n;
        }
        run_block(NULL,0);
#ifdef VERIFY_OUTPUT
        if(reference) expected=used; else assert(expected==used);
#endif
        if(!id || (id>3 && id%3==1)) base=row;
        assert(row.normal==base.normal && row.repaired==base.repaired && row.frames==base.frames && row.candidates==base.candidates);
    }
}
static int64_t ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec*1000000000+t.tv_nsec;
}
static uint8_t input[BLOCKS][16384];
int main(int argc, char **argv) {
    if (fread(input, sizeof(input), 1, stdin) != 1) return 1;
    gain_init(); prepare_arms();
    unsigned rounds = atoi(argv[1]);
    if (rounds==1) {
        for(unsigned i=0;i<16;i++)input[i][1024+i]^=127;
        simulate((uint8_t *)input);
        for(unsigned i=0;i<16;i++)input[i][1024+i]^=127;
    }
    for (unsigned r=0;r<rounds;r++) for(unsigned j=0;j<ARMS;j++) {
        unsigned id = (r/2*12 + (r%2 ? ARMS-1-j : j)) % ARMS;
#ifdef VERIFY_OUTPUT
        used=0; reference=!id || (id>3 && id%3==1);
#endif
        begin_pass(id);
        for(unsigned i=0;i<WARM;i++) run_block(input[i],8192);
        begin_pass(id);
        unsigned timed=0;
        uint64_t sum=0;
        for(index_in_pass=0;index_in_pass<BLOCKS;index_in_pass++) {
            uint8_t *iq = input[index_in_pass];
            broadcasts = 0;
            int64_t before = ns();
            SELECT_HERE
            int64_t start = ns();
            run_block(iq,8192);
            int64_t split = ns();
            shadow_t out;
            bool ready = shadow_block(iq,&out);
            COMMIT_HERE
            sum += ns()-start;
            if (++timed==256) {
                published_mean=sum/256;
                sum=timed=0;
            }
            int64_t end = ns();
            if (!record_block(split-start,end-before,ready,!timed)) return 2;
        }
#ifdef VERIFY_OUTPUT
        if(reference) expected=used; else assert(expected==used);
#endif
        char line[256]; format_row(line,sizeof(line),&row); puts(line);
    }
}
'''.replace('SELECT_HERE',SELECT).replace('COMMIT_HERE',COMMIT)


# Keep the host corpus split by signal conditions to avoid averaging away a regression.
def inputs():
    iq, _ = corpus(512)
    size = 320*16384
    # Separate repeated frames with the same guard as the synthetic reference.
    for name, data in [('quiet', iq[-262144:]), ('busy', iq),
                       ('damaged', iq[131072+128*1024:131072+129*1024]+iq[131072+729*1024:131072+1229*1024]),
                       ('collisions', iq[131072:131072+128*1024])]:
        yield name, (data*(size//len(data)+1))[:size]


# Parse and verify all immutable result columns before comparing matched arms.
def parse(line):
    values = list(map(int,line.split(',')))
    require(len(values)==len(FIELDS), 'Incomplete row')
    return dict(zip(FIELDS,values))


def check(rows):
    require(len(rows)==37 and sorted(r['arm'] for r in rows)==list(range(37)), 'Missing arm')
    by_id = sorted(rows,key=lambda x:x['arm'])
    for r in rows:
        require(min(r['gain147'],r['gain293'],r['publish256'])>0, 'Missing periodic event')
        final = r['arm']>0 and not r['arm']%3
        require(r['rollover']==int(final) and bool(r['minute160'])==final, 'Wrong rollover')
        require(0<r['decode_sum']<=r['worker_sum'] and r['worker_peak']>=r['worker_p99']>0, 'Bad clock')
        control = by_id[0 if r['arm']<=3 else 1+(r['arm']-1)//3*3]
        for key in ('normal','frames','candidates','repaired'):
            require(r[key]==control[key], (key,r,control))


# Validate the seed-412 fixtures independently of the measured timing differences.
CREDITS = {'quiet':[0]*12, 'busy':[0,189,303,600,39,336,300,636,200,1092,1728,2234],
           'damaged':[0,0,0,0,0,1100,1009,2100,0,0,2109,3109],
           'collisions':[0,2520,0,0,0,0,0,0,0,2520,2520,2520]}


def verify_round(name, rows, r):
    check(rows)
    for j,row in enumerate(rows):
        arm = (r//2*12 + (36-j if r%2 else j))%37
        require(row['arm']==arm,'Arm order')
        expected = CREDITS[name][arm//3-1] if arm and not arm%3 else 0
        require(row['published']==expected,'Credit mismatch')


# Inject faults only into a copy of the untimed validation results.
def negative_checks(rows):
    for field in ('normal','published','rollover','gain147','worker_sum','arm',None):
        bad = [row.copy() for row in rows]
        if field is None:
            bad.pop()
        else:
            bad[6][field] = 0 if field!='normal' else bad[6][field]^1
        try:
            verify_round('busy',bad,0)
        except RuntimeError:
            continue
        raise RuntimeError(('Missed mutation',field))


# Run instrumented memory checks independently of the optimized measurements.
def host():
    with TemporaryDirectory(dir=ROOT/'.qualification') as temp:
        main = Path(temp)
        sources = generate(main,True)
        (main/'host.c').write_text(HOST)
        args = ['cc','-iquote',fw,'-iquote',ROOT/'components/autogain', *sources,'host.c','modes.c','decoder_options.c',
                fw/'shadow.c',ROOT/'components/autogain/autogain.c','-lm','-o','bench']
        results = []
        # Bind the measurement to the actual compiler, flags, seed and sources.
        compiler = run(['cc','--version'],stdout=PIPE,text=True,check=True).stdout.splitlines()[0]
        seed = int(os.getenv('SEED','412'))
        require(seed==412,'Expected credit fixture seed 412')
        digest = sha256()
        for path in [here/'timing.py',here/'timing.inc',here/'run.py',fw/'modes.c',fw/'modes.h',
                     fw/'decoder_options.c',fw/'decoder_options.h',fw/'shadow.c',fw/'shadow.h',
                     ROOT/'components/autogain/autogain.c',ROOT/'components/autogain/autogain.h']:
            digest.update(path.read_bytes())
        require(len(MASKS)*3+1 == 37 and 74*328+1344 == 25616, 'Schedule')
        for flags, rounds in [(['-O1','-DVERIFY_OUTPUT','-fsanitize=address,undefined','-fno-sanitize-recover=all'],1),(['-O2'],30)]:
            run(args+flags, cwd=main, check=True)
            if rounds>1:
                build_id = sha256((main/'bench').read_bytes()).hexdigest()
                # Check all compiled entries and the two distinct candidate functions.
                asm = run(['objdump','-d','bench'],cwd=main,stdout=PIPE,text=True,check=True).stdout
                for symbol in ['original_feed','modes_feed','runtime_modes_feed','candidate_stock','candidate_enabled',
                               *(f'fixed{mask}_modes_feed' for mask in MASKS)]:
                    require('<'+symbol+'>:' in asm,symbol)
            for name,data in inputs():
                capture = int.from_bytes(sha256(data).digest()[:8],'big')
                p = run(['./bench',str(rounds)],cwd=main,input=data,stdout=PIPE,check=True)
                rows = list(map(parse,p.stdout.decode().splitlines()))
                require(len(rows)==37*rounds,'Incomplete host run')
                for r in range(rounds):
                    group = rows[37*r:37*r+37]
                    verify_round(name,group,r)
                    if rounds==1 and name=='busy': negative_checks(group)
                    if rounds>1:
                        results.extend([[build_id,name,capture,r,i,*v.values(),digest.hexdigest(),compiler,'-O2',seed]
                                        for i,v in enumerate(group)])
                print(name,rounds,'rounds verified',flush=True)
        path = here/'timing-host.csv'
        if path.exists():
            require(path.read_bytes()==(here/'timing-host-before.csv').read_bytes(),'Preserve existing measurements')
        with path.open('w') as output:
            csv.writer(output,lineterminator='\n').writerows([KEYS+FIELDS+['source','compiler','flags','seed'],*results])


# Keep the live cursor independent of the replay and retain the production publication fence.
def instrument(main):
    path = main/'decoder.c'
    code = path.read_text()
    code = replace(code, '        feed_submit(msg, length, ticks, signal, session);', '        (void)ticks;')
    code = replace(code, '// Never join frames', '#include "timing.inc"\n// Never join frames')
    code = replace(code, '    modes_prepare();', '    timing_init();')
    start = code.index('    // Bind a single mask')
    end = code.index('    // Slide the lower bound',start)
    code = code[:start]+'''    bool gap = fresh || epoch != item->stamp.epoch || decoder.received != item->stamp.first;
    epoch = item->stamp.epoch;
    decoder.received = item->stamp.first + BLOCK_BYTES / 2;
    bool reset = false, warm = false;
    const uint8_t *iq = select_block(item->iq, gap, &reset, &warm);
    if (reset) {
        timed = 0;
        sum_us = meter_us = 0;
    }
    if (!iq) {
        if (gap) shadow_reset(fresh);
        iq = item->iq;
    }
    const bool testing = progress > SKIP + BLOCKS && completed >= 0 && completed < RUNS;
    const int64_t outer = esp_timer_get_time();
    if (testing) {
        '''+SELECT+'''
    }
'''+code[end:]
    code = replace(code,'    decoder.credits = (modes_counts_t){0};','')
    code = replace(code,'    modes_feed(&decoder, item->iq, BLOCK_BYTES / 2, count_frame);',
                   '    if (testing) run_block(iq, BLOCK_BYTES / 2);')
    code = replace(code,'shadow_block(item->iq,','shadow_block(iq,')
    code = replace(code,'decoder_options_commit_block(&decoder, broadcasts, end);','if (testing) { '+COMMIT+' }')
    code = replace(code,'    unsigned elapsed = end - start;', '    bool published = false;\n    unsigned elapsed = end - start;')
    code = replace(code,'            stats.mean_us = sum_us / 256;', '            published = true;\n            stats.mean_us = sum_us / 256;')
    pos = code.index('\n}',code.index('if (++timed == 256)'))
    code = code[:pos]+'''
    const int64_t stop = esp_timer_get_time();
    if (!testing || warm) return;
    if (!record_block(measured-start, stop-outer, ready, published)) {
        completed = -3;
    } else if (index_in_pass == BLOCKS-1) {
        row.stack = uxTaskGetStackHighWaterMark(NULL);
        rows[completed] = row;
        completed++;
    }'''+code[pos:]
    path.write_text(code)
    # Do not provide any path to confirm the image, even via the ordinary browser UI.
    path = main/'boot_policy.c'
    code = path.read_text()
    start = code.index('    // Only an active trial may transition')
    path.write_text(code[:start]+'    return ESP_ERR_INVALID_STATE;'+code[code.index('\n}',start):])
    path = main/'acquisition.c'
    path.write_text(replace(path.read_text(),'status.automatic_enabled = request.automatic;', 'status.automatic_enabled = false;'))
    path = main/'web.c'
    path.write_text('#include <stdlib.h>\n'+replace(path.read_text(),'    if (strcmp(req->uri, "/api/wifi/scan"))', '''    if (!strncmp(req->uri, "/api/info?first=", 16)) {
        extern void timing_report(cJSON *, unsigned);
        cJSON *doc = diagnostics("/api/info");
        if (!doc) return reject(req, 500, "No memory");
        timing_report(doc, strtoul(req->uri+16, NULL, 10));
        return json(req, doc);
    }
    if (strcmp(req->uri, "/api/wifi/scan"))'''))


# Compile in a new directory. Never use the production OTA helper.
def build():
    PROJECT.mkdir(parents=True)
    for folder in ('components','managed_components','main'):
        copytree(fw.parent/folder, PROJECT/folder)
    for name in ('CMakeLists.txt','dependencies.lock','partitions.csv','sdkconfig','sdkconfig.defaults'):
        copy2(fw.parent/name,PROJECT/name)
    main = PROJECT/'main'
    sources = generate(main,False)
    instrument(main)
    path = main/'CMakeLists.txt'
    path.write_text(replace(path.read_text(),'idf_component_register(SRCS ', 'idf_component_register(SRCS '+' '.join(sources)+' '))
    path = PROJECT/'CMakeLists.txt'
    path.write_text(replace(path.read_text(),'"0.15.0"','"0.15.0-timing"'))
    run(['docker','run','--rm','--pull','never','--network','none','--user',f'{os.getuid()}:{os.getgid()}',
         '-e','HOME=/tmp','-e','IDF_TARGET=esp32p4','-e','IDF_COMPONENT_CHECK_NEW_VERSION=0',
         '-v',f'{ROOT}/components/autogain:/components/autogain:ro','-v',f'{PROJECT}:/project',
         '-v',f'{ROOT}/ui/dist:/ui:ro','-w','/project','espressif/idf:v5.5.4','bash','-ec',
         'idf.py build && riscv32-esp-elf-objdump -d build/adsb_p4.elf >build/disassembly'],check=True)
    asm = (PROJECT/'build/disassembly').read_text()
    for name in ('feed_submit','esp_ota_mark_app_valid_cancel_rollback'):
        require('<'+name+'>:' not in asm, name)
    for name in ['original_feed','runtime_modes_feed','modes_feed',*[f'fixed{m}_modes_feed' for m in MASKS]]:
        require('<'+name+'>:' in asm,name)
    print('Trial digest',sha256((PROJECT/'build/adsb_p4.bin').read_bytes()).hexdigest())

# Treat forward/reverse averages as the independent units, never individual blocks.
def bounds(values, t):
    center = mean(values)
    margin = t*stdev(values)/math.sqrt(len(values))
    return center-margin, center, center+margin


def compare(groups, t, scale=1):
    passed = True
    pairs = [('default',0,0,3)]
    for i,mask in enumerate(MASKS):
        fixed = 3*i+1
        pairs.extend([('selection',mask,fixed,fixed+1), ('accounting',mask,fixed+1,fixed+2),
                      ('combined',mask,fixed,fixed+2), ('feature',mask,0,fixed+2)])
    for kind,mask,a,b in pairs:
        delta, pct, tail = [], [], []
        for g in groups:
            controls = [(r[a],r[b]) for r in g]
            delta.append(mean((y['worker_sum']-x['worker_sum'])/(320*scale) for x,y in controls))
            pct.append(mean(100*(y['worker_sum']/x['worker_sum']-1) for x,y in controls))
            tail.append(mean((y['worker_p99']-x['worker_p99'])/scale for x,y in controls))
        lo,mid,hi = bounds(pct,t)
        low,avg,high = bounds(tail,t)
        verdict = ('feature cost' if kind=='feature' else 'fail' if lo>1 or low>100 else
                   'inconclusive' if hi>1 or high>100 else 'pass')
        passed &= verdict in ('feature cost','pass')
        print(kind,mask,f'{mean(delta):+.2f} us {mid:+.2f}% [{lo:.2f},{hi:.2f}] p99 {avg:+.2f} us [{low:.2f},{high:.2f}]',
              verdict, 'detected slowdown' if lo>0 or low>0 else '')
    return passed


# Reject duplicate boots, incomplete pairs and reordered or nonrepeatable outputs.
def report():
    passed = True
    for platform in (('host',) if '--host-only' in sys.argv else ('host','p4')):
        scale = 1000 if platform=='host' else 1
        if platform=='host':
            print('Host worker estimates in us without FreeRTOS scheduling or hardware locks')
            captures_by_name = {name:int.from_bytes(sha256(data).digest()[:8],'big') for name,data in inputs()}
        path = here/f'timing-{platform}.csv'
        if not path.exists():
            passed = False
            print(platform,'unverified')
            continue
        builds = {}
        metadata = {}
        with path.open() as stream:
            for line in csv.DictReader(stream):
                if platform=='host':
                    identity = tuple(line[k] for k in ('source','compiler','flags','seed'))
                    require(identity==metadata.setdefault(line['build'],identity) and identity[2:]==('-O2','412'), 'Build mismatch')
                rows = builds.setdefault(line['build'],{}).setdefault(line['boot'],[])
                require(int(line['round'])*37+int(line['order'])==len(rows),'Order mismatch')
                rows.append({k:int(line[k]) for k in FIELDS+['capture']})
        require(builds,'Empty report')
        for digest,boots in builds.items():
            if platform=='host':
                require(list(boots)==list(CREDITS),'Missing or reordered corpus')
            print(platform,digest)
            captures = []
            for boot,rows in boots.items():
                require(len(rows)==(1110 if platform=='host' else 74),'Missing rounds')
                crc = rows[0]['capture']
                require(all(row['capture']==crc for row in rows),'Capture changed')
                groups = []
                for j in range(0,len(rows),74):
                    first,second = rows[j:j+37],rows[j+37:j+74]
                    if platform=='host':
                        require(crc==captures_by_name[boot],'Wrong input')
                        verify_round(boot,first,j//37)
                        verify_round(boot,second,j//37+1)
                    else:
                        check(first); check(second)
                    offset = (j//74*12 if platform=='host' else crc)%37
                    for i,(a,b) in enumerate(zip(first,reversed(second))):
                        require(a['arm']==(offset+i)%37 and all(a[k]==b[k] for k in FIELDS[:6]),'Pair mismatch')
                    groups.append([{r['arm']:r for r in batch} for batch in (first,second)])
                peak = max(r['worker_p99'] for r in rows)/scale
                passed &= peak < 3413.33
                print(boot, 'max p99',peak,'event ranges',
                      [(min(r[k] for r in rows if r[k])/scale,max(r[k] for r in rows)/scale) for k in FIELDS[8:12]])
                if platform=='host':
                    passed &= compare(groups,1.761,scale)
                else:
                    captures.extend(groups)
            if platform=='p4':
                if len(captures) not in (3,5):
                    passed = False
                    print('unverified')
                else: passed &= compare(captures[:3],2.920)
                if len(captures)==5:
                    print('Exploratory extension')
                    passed &= compare(captures,2.132)
    if not passed: raise SystemExit(1)

if __name__ == '__main__':
    {'host':host,'build':build,'report':report}[sys.argv[1]]()

