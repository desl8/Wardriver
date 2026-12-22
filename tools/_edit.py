import re

def rep(path, pairs, regex=False):
    data = open(path, 'rb').read().decode('utf-8')
    crlf = '\r\n' in data
    if crlf:
        data = data.replace('\r\n', '\n')
    for old, new in pairs:
        if regex:
            n = len(re.findall(old, data))
            if n == 0:
                raise SystemExit('NOT FOUND in %s: %r' % (path, old[:80]))
            data = re.sub(old, new, data)
        else:
            if old not in data:
                raise SystemExit('NOT FOUND in %s: %r' % (path, old[:80]))
            data = data.replace(old, new)
    if crlf:
        data = data.replace('\n', '\r\n')
    open(path, 'wb').write(data.encode('utf-8'))
    print('ok', path)

def lines_remove(path, patterns):
    """Remove whole lines whose stripped text matches any regex pattern."""
    data = open(path, 'rb').read().decode('utf-8')
    crlf = '\r\n' in data
    if crlf:
        data = data.replace('\r\n', '\n')
    out = []
    for l in data.split('\n'):
        if any(re.search(p, l) for p in patterns):
            continue
        out.append(l)
    data = '\n'.join(out)
    if crlf:
        data = data.replace('\n', '\r\n')
    open(path, 'wb').write(data.encode('utf-8'))
    print('ok lines', path)
