import re, sys
p = sys.argv[1]
lines = open(p, 'r', encoding='utf-8').read().split('\n')
def find_end(start):
    # brace match from start line
    depth = 0; seen = False
    for i in range(start, len(lines)):
        l = lines[i]
        # crude: strip // comments and strings
        l2 = re.sub(r'//.*', '', l)
        l2 = re.sub(r'"(\\.|[^"\\])*"', '""', l2)
        l2 = re.sub(r"'(\\.|[^'\\])*'", "''", l2)
        for ch in l2:
            if ch == '{': depth += 1; seen = True
            elif ch == '}':
                depth -= 1
                if seen and depth == 0: return i
        if not seen and ';' in l and i > start: return i
    return len(lines)-1
for i, l in enumerate(lines):
    if not l or l[0] in ' \t#}/':
        continue
    if re.match(r'[A-Za-z_][\w:<>,&* ]*\b([A-Za-z_]\w*)\s*\(', l) and ';' not in l.split('//')[0]:
        e = find_end(i)
        print(f'{i+1}-{e+1}: {l[:90]}')
    elif l.startswith('static ') and '(' in l and ';' not in l.split('//')[0]:
        e = find_end(i)
        print(f'{i+1}-{e+1}: {l[:90]}')
