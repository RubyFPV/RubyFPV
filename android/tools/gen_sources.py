import re, os, sys
root = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
mk = open(os.path.join(root, 'Makefile')).read().replace('\\\n', ' ')
vars = {}
# Only the generic (non radxa) branch matters for definitions that differ; collect last definitions
for line in mk.split('\n'):
    m = re.match(r'^([A-Z0-9_]+)\s*:?=\s*(.*)$', line)
    if m:
        vars[m.group(1)] = m.group(2)
def expand(s):
    for _ in range(5):
        s = re.sub(r'\$\(([A-Z0-9_]+)\)', lambda m: vars.get(m.group(1), ''), s)
    return s
targets = {}
for line in mk.split('\n'):
    m = re.match(r'^(ruby_[a-z_0-9]+)\s*:\s*(.*)$', line)
    if m:
        targets[m.group(1)] = expand(m.group(2)).split()
def sources(objs):
    out = []
    for o in objs:
        if not o.endswith('.o'): continue
        base = o[:-2]
        for ext in ('.cpp', '.c'):
            if os.path.exists(os.path.join(root, base + ext)):
                p = base + ext
                if p not in out: out.append(p)
                break
        else:
            sys.stderr.write('missing source for %s\n' % o)
    return out
want = ['ruby_central', 'ruby_rt_station', 'ruby_rx_telemetry', 'ruby_tx_rc']
res = {t: sources(targets[t]) for t in want}
# Renderer: Raspberry (software) renderer instead of the Radxa Cairo/DRM one.
rm = {'code/renderer/render_engine_cairo.cpp', 'code/renderer/drm_core.c', 'code/renderer/fbg_dispmanx.c'}
res['ruby_central'] = [s for s in res['ruby_central'] if s not in rm]
for f in ['code/renderer/lodepng.c', 'code/renderer/nanojpeg.c', 'code/renderer/fbgraphics.c', 'code/renderer/render_engine_raw.cpp']:
    if f not in res['ruby_central']: res['ruby_central'].append(f)
# Each component's main source first, shared base/radio code is common.
mains = {'ruby_central': 'code/r_central/ruby_central.cpp', 'ruby_rt_station': 'code/r_station/ruby_rt_station.cpp',
         'ruby_rx_telemetry': 'code/r_station/ruby_rx_telemetry.cpp', 'ruby_tx_rc': 'code/r_station/ruby_tx_rc.cpp'}
with open(sys.argv[1], 'w') as f:
    f.write('# Generated from the top level Makefile (target dependency lists) by\n')
    f.write('# android/tools/gen_sources.py; paths are relative to the repository root.\n')
    f.write('# ruby_central uses the software (Raspberry Pi) renderer with the Android\n# fbgraphics backend instead of the Radxa Cairo/DRM renderer.\n\n')
    for t in want:
        var = t.upper() + '_SOURCES'
        srcs = [s for s in res[t] if s != mains[t]]
        f.write('set(%s_MAIN ${RUBY_ROOT}/%s)\n' % (t.upper(), mains[t][len(''):]))
        f.write('set(%s\n' % var)
        for s in srcs:
            f.write('   ${RUBY_ROOT}/%s\n' % s)
        f.write(')\n\n')
