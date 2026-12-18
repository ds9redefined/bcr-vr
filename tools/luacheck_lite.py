"""Rough checks for bcrvr.lua without a Lua interpreter:
balanced blocks/brackets, and bare global names (fatal in the game's strict mode).
usage: python -I luacheck_lite.py file.lua"""
import re, sys
src = open(sys.argv[1], encoding='utf-8').read()
# strip long comments, comments and strings, keeping line numbers
out = []; i = 0; n = len(src)
while i < n:
    if src.startswith('--[[', i):
        j = src.index(']]', i); out.append('\n' * src.count('\n', i, j)); i = j + 2; continue
    if src.startswith('[[', i):
        j = src.index(']]', i); out.append('""' + '\n' * src.count('\n', i, j)); i = j + 2; continue
    if src.startswith('--', i):
        j = src.find('\n', i); i = n if j < 0 else j; continue
    c = src[i]
    if c in '"\'':
        j = i + 1
        while src[j] != c:
            if src[j] == '\\': j += 1
            if src[j] == '\n': sys.exit('unterminated string at line %d' % (src.count('\n', 0, i) + 1))
            j += 1
        out.append('""'); i = j + 1; continue
    out.append(c); i += 1
code = ''.join(out)
toks = [(m.group(), code.count('\n', 0, m.start()) + 1) for m in re.finditer(r'[A-Za-z_]\w*|[()\[\]{}]', code)]
stack = []; pairs = {')': '(', ']': '[', '}': '{'}; err = 0
for t, l in toks:
    if t in ('function', 'if', 'repeat'): stack.append((t, l, 'body'))
    elif t == 'do':
        if stack and stack[-1][0] in ('for', 'while') and stack[-1][2] == 'open': stack[-1] = (stack[-1][0], stack[-1][1], 'body')
        else: stack.append((t, l, 'body'))
    elif t in ('for', 'while'): stack.append((t, l, 'open'))
    elif t == 'end':
        k = stack.pop() if stack else None
        if not k or k[0] in ('repeat', '(', '[', '{'): print('bad end at', l, k); err = 1
    elif t == 'until':
        k = stack.pop()
        if k[0] != 'repeat': print('bad until at', l, k); err = 1
    elif t in '([{': stack.append((t, l, ''))
    elif t in ')]}':
        k = stack.pop()
        if k[0] != pairs[t]: print(t, 'at line', l, 'closes', k); err = 1
if stack: print('unclosed:', stack); err = 1
kw = set('and break do else elseif end false for function if in local nil not or repeat return then true until while self'.split())
declared = set()
for m in re.finditer(r'local\s+function\s+(\w+)', code): declared.add(m.group(1))
for m in re.finditer(r'local\s+([\w\s,]+?)\s*(=|\n|$)', code): declared.update(v.strip() for v in m.group(1).split(','))
for m in re.finditer(r'function\s*[\w.:]*\s*\(([^)]*)\)', code): declared.update(v.strip() for v in m.group(1).split(','))
for m in re.finditer(r'for\s+([\w\s,]+?)\s+(=|in)', code): declared.update(v.strip() for v in m.group(1).split(','))
allowed = {'rawget', 'rawset', '_G'}
bad = {}
for m in re.finditer(r'(?<![\w.:])([A-Za-z_]\w*)', code):
    name = m.group(1)
    if name in kw or name in declared or name in allowed: continue
    if re.match(r'\s*=[^=]', code[m.end():m.end() + 3]): continue  # table field in a constructor
    bad.setdefault(name, []).append(code.count('\n', 0, m.start()) + 1)
if bad: print('possible bare globals:', bad); err = 1
# locals used before their declaration line (Lua resolves them as globals)
first_decl = {}
for m in re.finditer(r'^local\s+function\s+(\w+)|^local\s+([\w\s,]+?)\s*(?:=|\n)', code, re.M):  # top level only
    names = [m.group(1)] if m.group(1) else [v.strip() for v in m.group(2).split(',')]
    for v in names: first_decl.setdefault(v, code.count('\n', 0, m.start()) + 1)
for name, line in first_decl.items():
    for m in re.finditer(r'(?<![\w.:])%s(?!\w)' % re.escape(name), code):
        l = code.count('\n', 0, m.start()) + 1
        if re.match(r'\s*=[^=]', code[m.end():m.end() + 3]) and l < line: continue  # table field
        if l < line: print('%s used at line %d before its local declaration at %d' % (name, l, line)); err = 1; break
print('ok' if not err else 'problems found')
