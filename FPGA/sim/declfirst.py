"""Copy a Verilog file with every module-level net/reg declaration moved to the
top of its module, so ModelSim accepts the forward references Quartus allows.
'wire x = expr;' becomes 'wire x;' at the top and 'assign x = expr;' in place.
Pure reordering, no logic change. Usage: python declfirst.py in.v out.v
"""
import re
import sys

src = open(sys.argv[1], encoding='utf-8', errors='replace').read().splitlines()
out, decls = [], []
in_mod = False
mod_hdr_end = None
decl_re = re.compile(r'^\s*(\(\*.*?\*\)\s*)?(wire|reg)\b\s*(\[[^\]]+\])?\s*(.*)$')

i = 0
while i < len(src):
    line = src[i]
    s = line.strip()
    if s.startswith('module '):
        in_mod = True
        decls = []
        out.append(line)
        # header ends at the line with ');'
        while not src[i].rstrip().endswith(');'):
            i += 1
            out.append(src[i])
        mod_hdr_end = len(out)
        i += 1
        continue
    if s.startswith('endmodule'):
        out[mod_hdr_end:mod_hdr_end] = decls
        in_mod = False
        out.append(line)
        i += 1
        continue
    m = decl_re.match(line) if in_mod else None
    if m and not s.startswith('//'):
        attr, kind, rng, rest = m.group(1) or '', m.group(2), m.group(3) or '', m.group(4)
        code = rest.split('//')[0]
        if '=' in code and kind == 'wire':
            name = code.split('=')[0].strip()
            decls.append('\t%s%s %s %s;' % (attr, kind, rng, name))
            out.append(re.sub(r'^(\s*)(\(\*.*?\*\)\s*)?wire\b\s*(\[[^\]]+\])?\s*', r'\1assign ', line, count=1))
        else:
            decls.append(line)
        i += 1
        continue
    out.append(line)
    i += 1

open(sys.argv[2], 'w', encoding='utf-8').write('\n'.join(out) + '\n')
