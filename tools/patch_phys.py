#!/usr/bin/env python3
"""Rewrites Direct3D's physical-to-virtual address conversions in the
recompiled code (recomp/out/ppc_recomp.*.cpp).

On the 360, D3D turns a GPU (physical) address back into a CPU pointer with
`addis rX,rY,-16384`, i.e. physical + 0xC0000000. Here every "physical"
allocation is a guest address in 0x80000000.., and physical = address &
0x1FFFFFFF, so the right CPU pointer is physical + 0x80000000. Without this
D3D reads and writes 0xC0xxxxxx, outside the guest arena (the crash entering
1-1). Only functions in D3D's range (82260000..822B0000) are touched.
Safe to run more than once; tools/build_recomp_ps3.sh runs it."""
import glob, os, re, sys

root = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'recomp', 'out')
LO, HI = 0x82260000, 0x822B0000
fn_re = re.compile(r'PPC_FUNC_IMPL\(__imp__sub_([0-9A-F]+)\)')
add_re = re.compile(r'^(\s*ctx\.r\d+\.s64 = ctx\.r\d+\.s64 \+ )-1073741824;(.*)$')
total = 0
for path in sorted(glob.glob(os.path.join(root, 'ppc_recomp.*.cpp'))):
    lines = open(path).read().split('\n')
    fn, changed = 0, 0
    for i, l in enumerate(lines):
        m = fn_re.match(l)
        if m:
            fn = int(m.group(1), 16)
            continue
        if not (LO <= fn < HI):
            continue
        m = add_re.match(l)
        if m and i > 0 and re.search(r'// addis r\d+,r\d+,-16384', lines[i - 1]):
            lines[i] = m.group(1) + '-2147483648;' + m.group(2) + ' // hybrid: physical + 0x80000000'
            changed += 1
    if changed:
        open(path, 'w').write('\n'.join(lines))
        print('%s: %d' % (os.path.basename(path), changed))
        total += changed
print('patch_phys: %d conversions rewritten' % total)
