#!/usr/bin/env python3
"""Changes test programs at random. The compiler must never crash, and whatever it accepts must
run without a memory error or a leak. Usage: tests/fuzz.py [seconds] [seed]"""
import os, random, re, subprocess, sys, tempfile, time
from concurrent.futures import ThreadPoolExecutor

os.chdir(os.path.join(os.path.dirname(__file__), '..'))
seconds, seed = float(sys.argv[1]) if len(sys.argv) > 1 else 50, int(sys.argv[2]) if len(sys.argv) > 2 else int(time.time())
checked = 'build/emp-asan'
sources = ['build/embed.c'] + [f'src/{n}' for n in os.listdir('src') if n.endswith('.c') and n != 'web.c']
if not os.path.exists(checked) or os.path.getmtime(checked) < max(os.path.getmtime(s) for s in sources):
    subprocess.run(['clang', '-std=gnu11', '-O1', '-g', '-w', '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined', '-o', checked] + sources, check=True)

token = re.compile(r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'])*\'|[A-Za-z_]\w*|\d[\w.]*|\?!!|->|::|&&|\|\||[=!<>+*/-]=|!!|\.\.=?|\S')
def functions(text):
    """Splits a file into top-level items, and main into statements, so that mutants stay small."""
    items, depth, start = [], 0, 0
    for m in token.finditer(text):
        if m[0] in '{': depth += 1
        if m[0] in '}': depth -= 1
        if depth == 0 and m[0] in ('}', ';'): items.append(text[start:m.end()]); start = m.end()
    return items
def statements(body):
    out, depth, start = [], 0, 0
    for m in token.finditer(body):
        if m[0] in ('{', '(', '['): depth += 1
        if m[0] in ('}', ')', ']'): depth -= 1
        if depth == 0 and m[0] in (';', '}'): out.append(body[start:m.end()]); start = m.end()
    return out

corpus, pieces = [], []
for name in sorted(os.listdir('tests/run')):
    if name.endswith('.em'):
        items = functions(re.sub(r'//.*', '', open('tests/run/' + name).read()))
        main = next(i for i in items if 'fn main()' in i)
        rest = [i for i in items if i is not main]
        body = statements(main[main.index('{') + 1:main.rindex('}')])
        corpus.append((rest, body))
for part in open('tests/errors/all.txt').read().split('### ')[1:]:
    items = functions(part[part.index('\n'):])
    main = next((i for i in items if 'fn main()' in i), None)
    if main: corpus.append(([i for i in items if i is not main], statements(main[main.index('{') + 1:main.rindex('}')])))

keywords = set('fn lt mut if else for in while loop match struct enum bind to true false nen print println main self Self as const'.split())
def names(text):
    return [m for m in token.finditer(text) if re.match(r'[a-z_]\w*$', m[0]) and m[0] not in keywords]
def edit(rng, text):
    """One plausible slip: the wrong variable, a missing or extra marker, a statement out of place."""
    how = rng.randrange(10)
    lines = text.split('\n')
    i, j = rng.randrange(len(lines)), rng.randrange(len(lines))
    if how <= 2:
        found = names(text)
        short = [m for m in found if len(m[0]) < 3]
        pool = short if short and rng.random() < .7 else found
        if not pool: return text
        a, b = rng.choice(pool), rng.choice(pool)
        return text[:a.start()] + b[0] + text[a.end():]
    if how <= 4:
        found = names(text)
        if not found: return text
        a = rng.choice(found)
        return text[:a.start()] + rng.choice(['#', '&', '&mut ', '*']) + text[a.start():]
    if how == 5:
        marks = [m for m in token.finditer(text) if m[0] in ('#', '&', '*', 'mut', '!', '!!', '$')]
        if not marks: return text
        a = rng.choice(marks)
        return text[:a.start()] + rng.choice(['', '', '!!', '!', '&']) + text[a.end():]
    if how == 6: lines.insert(j, lines[i])
    elif how == 7: lines.insert(min(j, len(lines) - 1), lines.pop(i))
    elif how == 8: lines.pop(i)
    else:
        found = names(text)
        if not found: return text
        v = rng.choice(found)[0]
        lines.insert(j, rng.choice([f'${v};', f'lt q1 = &{v};', f'lt q2 = #{v};', f'lt q3 = {v};', f'{v} = {v};', f'lt q4 = &mut {v};', f'println!("{{{v}}}");', f'if (1 < 2) {{ lt q5 = #{v}; }}', f'{{ lt !{v}2 = &{v}; }}', f'%fn!!;', f'for q6 in 0..2 {{ lt q7 = &{v}; }}', f'lt q8 = [{v}, {v}];']))
    return '\n'.join(lines)
def noise(rng, text):
    words = list(token.finditer(text))
    if not words: return text
    a, b = rng.choice(words), rng.choice(words)
    return text[:a.start()] + rng.choice(['', b[0] + ' ', b[0] + ' ' + a[0]]) + text[a.end():]
def mutant(rng):
    rest, body = rng.choice(corpus)
    parts = [re.sub(r'([;{])\s', r'\1\n', p) for p in body]      # one statement per line
    if len(parts) > 10 and 'lt ' not in ''.join(p for p in parts if not p.strip().startswith('{')):
        at = rng.randrange(len(parts) - 4)
        parts = parts[at:at + 5]
    text = '\n'.join(parts)
    if rng.random() < .15: text = noise(rng, text)
    else:
        for _ in range(rng.choice([1, 2, 2, 3])): text = edit(rng, text)
    if rest and rng.random() < .3:
        rest = list(rest)
        k = rng.randrange(len(rest))
        rest[k] = edit(rng, re.sub(r'([;{])\s', r'\1\n', rest[k]))
    return '\n'.join(rest) + '\nfn main() {\n' + text + '\n}'

folder = tempfile.mkdtemp()
end = time.time() + seconds
def limited(cmd, t):
    try: return subprocess.run(cmd, capture_output=True, timeout=t, stdin=subprocess.DEVNULL)
    except subprocess.TimeoutExpired: return None
def work(n):
    rng = random.Random(seed * 1000 + n)
    tried = ran = 0
    found = []
    while time.time() < end:
        text = mutant(rng)
        path = f'{folder}/{n}.em'
        open(path, 'w').write(text)
        r = limited([checked, 'check', path], 10)
        tried += 1
        if r is None or r.returncode not in (0, 1): found.append(('compiler', text, 'too slow' if r is None else r.stderr.decode('utf8', 'replace')[-1500:])); continue
        if r.returncode: continue
        exe = f'{folder}/{n}.out'
        r = limited(['build/emp', 'build', path, '-O1', '--sanitize', '-o', exe], 30)
        if r is None or r.returncode: found.append(('backend', text, r.stderr.decode('utf8', 'replace')[-1500:] if r else 'too slow')); continue
        r = limited([exe], 3)
        ran += 1
        if r and (b'Sanitizer' in r.stderr or b'runtime error' in r.stderr or b'never freed' in r.stderr or r.returncode < 0) and b'stack-overflow' not in r.stderr:
            found.append(('program', text, r.stderr.decode('utf8', 'replace')[:1500]))
    return tried, ran, found
with ThreadPoolExecutor(6) as pool: results = list(pool.map(work, range(6)))
seen, count = set(), 0
os.makedirs('build/fuzz', exist_ok=True)
for kind, text, why in (f for r in results for f in r[2]):
    count += 1
    key = kind + ''.join(re.findall(r'#[0-3] 0x\w+ in (\S+)|(runtime error: .{40})|(error: .{30})|(never freed)', why)[0:3].__str__())
    if key in seen: continue
    seen.add(key)
    path = f'build/fuzz/{len(seen)}.em'
    open(path, 'w').write(text)
    print(f'{kind}: {path}\n  ' + '\n  '.join(l for l in why.split('\n') if re.search(r'#[0-4] |rror|freed|slow', l))[:700])
print(f'seed {seed}: {sum(r[0] for r in results)} programs tried, {sum(r[1] for r in results)} accepted and run, {count} problems ({len(seen)} kinds)')
sys.exit(bool(count))
