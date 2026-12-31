#!/usr/bin/env python3
"""focus_tool.py TREE.txt OUT_MOD_FOLDER [--texts TREE.csv]
Turns one readable focus tree into ordinary Victoria 2 script (decisions, events, modifiers), a layout file for the
window and texts. Writes nothing if anything is wrong with the tree."""
import re, sys, os, argparse

def tokens(s):
    s = re.sub(r'#[^\n]*', '', s)
    return re.findall(r'"[^"]*"|[{}=]|[^\s{}="]+', s)
def parse(t, i=0, top=True):
    """[(key, value or list)] ; bare words become (None, word)"""
    out = []
    while i < len(t):
        if t[i] == '}':
            if top: raise SystemExit('one } too many')
            return out, i + 1
        k = t[i]
        if i + 1 < len(t) and t[i+1] == '=':
            if t[i+2] == '{': v, i = parse(t, i + 3, False)
            else: v, i = t[i+2], i + 3
            out.append((k, v))
        else: out.append((None, k)); i += 1
    if not top: raise SystemExit('a } is missing')
    return out, i
def script(b, d):
    r = ''
    for k, v in b:
        if k is None: r += '\t'*d + v + '\n'
        elif isinstance(v, list): r += '\t'*d + k + ' = {\n' + script(v, d+1) + '\t'*d + '}\n'
        else: r += '\t'*d + f'{k} = {v}\n'
    return r
def get(b, k, default=None):
    for a, v in b:
        if a == k: return v
    return default
def every(b, k): return [v for a, v in b if a == k]
def words(b): return [v for k, v in b if k is None]
FLAG = lambda f: [('has_country_flag', f)]
NOT = lambda b: [('NOT', b)]

class Focus: pass

def main():
    ap = argparse.ArgumentParser(); ap.add_argument('tree'); ap.add_argument('out'); ap.add_argument('--texts')
    a = ap.parse_args()
    root, _ = parse(tokens(open(a.tree, encoding='utf-8').read())); tree = get(root, 'tree')
    if tree is None: raise SystemExit('no tree = { } in the file')
    errors, warnings = [], []
    tid = get(tree, 'id'); owner = get(tree, 'owner'); first = int(get(tree, 'first_event_id')); y0, y1 = int(get(tree, 'from')), int(get(tree, 'until'))
    texts = {}
    if a.texts:
        for n, l in enumerate(open(a.texts, encoding='utf-8'), 1):
            l = l.rstrip('\r\n')
            if not l or l.startswith(('#', 'CODE;')): continue
            p = l.split(';')
            if len(p) != 2: errors.append(f'{a.texts} line {n}: a text may not contain ";"')
            else: texts[p[0]] = p[1]
    known = {'id','at','icon','days','cost','while_running','needs','after','after_any','excludes','reveal','hint','settled_if','cancel_if','reviews','result','result_if_kept','result_otherwise','remember','ai','start'}
    F = {}
    for b in every(tree, 'focus'):
        f = Focus(); f.b = b; f.id = get(b, 'id')
        for k, _v in b:
            if k not in known: errors.append(f'{f.id}: unknown entry "{k}"')
        if not re.fullmatch(r'[a-z][a-z0-9_]*', f.id or ''): errors.append(f'bad id "{f.id}"')
        if f.id in F: errors.append(f'{f.id}: used twice')
        f.name = f'foc_{tid}_{f.id}'; f.x, f.y = (int(v) for v in words(get(b, 'at', [(None,'0'),(None,'0')])))
        f.icon = int(get(b, 'icon', '0')); f.days = int(get(b, 'days', '0'))
        f.after = words(get(b, 'after', [])); f.any = [words(v) for v in every(b, 'after_any')]; f.ex = words(get(b, 'excludes', []))
        f.rev = get(b, 'reviews'); F[f.id] = f
    order = list(F.values())
    for f in order:
        f.ev = first + 10 * order.index(f)
        if f.days < 1: errors.append(f'{f.id}: days missing')
        for o in f.after + f.ex + [w for g in f.any for w in g]:
            if o not in F: errors.append(f'{f.id}: unknown focus "{o}"')
        for o in f.ex:
            if o in F and f.id not in F[o].ex: errors.append(f'{f.id} excludes {o}, but {o} does not exclude {f.id}')
        for s in ('title', 'desc', 'result'):
            if a.texts and f'{f.name}_{s}' not in texts: errors.append(f'{f.id}: text {f.name}_{s} is missing')
        if get(f.b, 'hint') and a.texts and f'{f.name}_hint' not in texts: errors.append(f'{f.id}: hidden, but text {f.name}_hint is missing')
        if get(f.b, 'cancel_if') and a.texts and f'{f.name}_stopped' not in texts: errors.append(f'{f.id}: can stop by itself, but text {f.name}_stopped is missing')
        for k, v in get(f.b, 'cost', []):
            if k == 'treasury' and float(v) >= 0: errors.append(f'{f.id}: a cost must be negative')
        if f.rev:
            if int(get(f.rev,'every')) * int(get(f.rev,'times')) >= f.days: errors.append(f'{f.id}: the reviews take longer than the focus')
            if get(f.b, 'result_if_kept') is None: errors.append(f'{f.id}: reviews without result_if_kept')
    seen = {}
    for f in order:
        if (f.x, f.y) in seen: errors.append(f'{f.id} and {seen[(f.x,f.y)]} are on the same place')
        seen[(f.x, f.y)] = f.id
    if errors: fail(errors)
    # depth, cycles and boxes nobody can reach
    state = {}
    def visit(i, path):
        if i in path: errors.append('circle: ' + ' -> '.join(path[path.index(i):] + [i])); return
        if i in state: return
        state[i] = 1
        for o in F[i].after + [w for g in F[i].any for w in g]: visit(o, path + [i])
    for f in order: visit(f.id, [])
    if errors: fail(errors)
    def required(i):
        r = {i}
        for o in F[i].after: r |= required(o)
        for g in F[i].any:
            if len(g) == 1: r |= required(g[0])
        return r
    for f in order:
        r = required(f.id)
        for x in r:
            for y in F[x].ex:
                if y in r: errors.append(f'{f.id} can never be reached: it needs both {x} and {y}'); break
    remembered = [r for f in order for r in words(get(f.b, 'remember', []))]
    alltext = open(a.tree, encoding='utf-8').read()
    for r in set(remembered):
        if len(re.findall(r'\b%s\b' % re.escape(r), alltext)) < 3: warnings.append(f'"{r}" is remembered, but fewer than two places in this tree read it')
    if len(order) * 10 > 990: errors.append('too many focuses for one id range')
    if errors: fail(errors)

    busy = f'foc_{tid}_busy'
    def order_rules(f): # what the window draws by itself: earlier boxes, rivals, one at a time
        r = [('has_country_flag', F[o].name + '_done') for o in f.after]
        for g in f.any: r.append(('OR', [('has_country_flag', F[o].name + '_done') for o in g]))
        r += [('NOT', [('has_country_flag', F[o].name + '_done')]) for o in f.ex]
        r.append(('NOT', [('has_country_flag', busy)]))
        if f.rev: r.append(('NOT', [('check_variable', [('which', f.name + '_tickets'), ('value', '1')])]))
        return r
    def needs(f): # what the player is told
        r = []
        spend = -sum(float(v) for k, v in get(f.b, 'cost', []) if k == 'treasury')
        if spend > 0: r.append(('money', '%g' % spend))
        return r + get(f.b, 'needs', [])
    def allow(f): return order_rules(f) + get(f.b, 'reveal', []) + needs(f)
    def clear(f):
        r = [('clr_country_flag', f.name + '_run'), ('clr_country_flag', busy)]
        if get(f.b, 'while_running'): r.append(('remove_country_modifier', f.name + '_upkeep'))
        return r
    dec, evs, mods = [], [], []
    def start(f):
        r = list(get(f.b, 'cost', []))
        if get(f.b, 'while_running'): r.append(('add_country_modifier', [('name', f.name + '_upkeep'), ('duration', '-1')]))
        r += [('set_country_flag', busy), ('set_country_flag', f.name + '_run'), ('change_variable', [('which', f.name + '_tickets'), ('value', '1')])]
        if f.rev:
            r.append(('set_variable', [('which', f.name + '_kept'), ('value', '0')]))
            for k in range(int(get(f.rev, 'times'))): r.append(('country_event', [('id', str(f.ev + 1)), ('days', str((k+1) * int(get(f.rev, 'every'))))]))
        r += get(f.b, 'start', [])
        r.append(('country_event', [('id', str(f.ev)), ('days', str(f.days))]))
        return r
    def finish(f):
        r = clear(f) + [('set_country_flag', f.name + '_done')] + [('set_country_flag', w) for w in words(get(f.b, 'remember', []))]
        good = get(f.b, 'result', [])
        if not f.rev: return r + good
        kept = [('check_variable', [('which', f.name + '_kept'), ('value', get(f.b, 'result_if_kept'))])]
        r.append(('if', [('limit', kept)] + [('set_country_flag', f.name + '_kept')] + good))
        r.append(('if', [('limit', [('NOT', kept)])] + [('set_country_flag', f.name + '_lapsed')] + get(f.b, 'result_otherwise', [])))
        return r
    window = owner + [('year', str(y0))]
    for f in order:
        dec.append((f.name, [('potential', owner + [('ai', 'no'), ('year', str(y0)), ('NOT', [('year', str(y1))]), ('NOT', [('has_country_flag', f.name + '_done')]), ('NOT', [('has_country_flag', f.name + '_run')])] + order_rules(f) + get(f.b, 'reveal', [])),
            ] + ([('allow', needs(f))] if needs(f) else []) + [('effect', start(f)), ('ai_will_do', [('factor', '0')])]))
        s = get(f.b, 'settled_if')
        if s:
            dec.append((f.name + '_settle', [('potential', owner + [('NOT', [('has_country_flag', f.name + '_done')]), ('NOT', [('has_country_flag', f.name + '_run')])]),
                ('allow', [('year', str(y0))] + [('has_country_flag', F[o].name + '_done') for o in f.after] + s),
                ('effect', [('set_country_flag', f.name + '_done'), ('set_country_flag', f.name + '_settled')]), ('ai_will_do', [('factor', '1')])]))
        body = [('id', str(f.ev)), ('title', f'"{f.name}_finish"'), ('is_triggered_only', 'yes'),
            ('immediate', [('change_variable', [('which', f.name + '_tickets'), ('value', '-1')]),
                ('if', [('limit', FLAG(f.name + '_run') + [('NOT', [('check_variable', [('which', f.name + '_tickets'), ('value', '1')])])])] + finish(f))])]
        evs.append(body)
        if f.rev:
            evs.append([('id', str(f.ev + 1)), ('title', f'"{f.name}_review"'), ('is_triggered_only', 'yes'),
                ('immediate', [('if', [('limit', FLAG(f.name + '_run') + get(f.rev, 'check')), ('change_variable', [('which', f.name + '_kept'), ('value', '1')])])])])
        c = get(f.b, 'cancel_if')
        if c:
            evs.append([('id', str(f.ev + 2)), ('title', f'"{f.name}_title"'), ('desc', f'"{f.name}_stopped"'), ('picture', '"Administration"'),
                ('trigger', owner + FLAG(f.name + '_run') + c), ('mean_time_to_happen', [('days', '1')]), ('option', [('name', f'"foc_stopped_ok"')] + clear(f))])
        w = get(f.b, 'while_running')
        if w: mods.append((f.name + '_upkeep', w + [('icon', '6')]))
    dec.append((f'foc_{tid}_cancel', [('potential', owner + [('ai', 'no')] + FLAG(busy)), ('allow', [('always', 'yes')]),
        ('effect', [('clr_country_flag', busy)] + [x for f in order for x in clear(f) if x[1] != busy]), ('ai_will_do', [('factor', '0')])]))
    # the ai: one decision, then an event with one weighted option per focus; at most 11 can be open at once in a group
    groups = [order[i:i+11] for i in range(0, len(order), 11)]
    ai0 = first + 10 * len(order)
    open_any = [('AND', NOT(FLAG(f.name + '_done')) + allow(f)) for f in order]
    dec.append((f'foc_{tid}_ai', [('potential', owner + [('ai', 'yes'), ('year', str(y0)), ('NOT', [('year', str(y1))]), ('NOT', [('has_country_flag', busy)])]), ('allow', [('OR', open_any)]),
        ('effect', [('random_list', [(str(max(1, len(g))), [('country_event', [('id', str(ai0 + i)), ('days', '0')])]) for i, g in enumerate(groups)])] if len(groups) > 1 else [('country_event', [('id', str(ai0)), ('days', '0')])]),
        ('ai_will_do', [('factor', '1')])]))
    for i, g in enumerate(groups):
        opts = [('option', [('name', '"foc_ai_wait"'), ('ai_chance', [('factor', '0')])])]
        for f in g:
            w = get(f.b, 'ai', [('factor', '10')])
            blocked = [('modifier', [('factor', '0')] + NOT([('AND', NOT(FLAG(f.name + '_done')) + NOT(FLAG(f.name + '_run')) + allow(f))]))]
            opts.append(('option', [('name', f'"{f.name}_title"')] + start(f) + [('ai_chance', w + blocked)]))
        evs.append([('id', str(ai0 + i)), ('title', f'"foc_{tid}_ai"'), ('desc', f'"foc_{tid}_ai"'), ('picture', '"Administration"'), ('is_triggered_only', 'yes')] + opts)

    os.makedirs(a.out + '/decisions', exist_ok=True); os.makedirs(a.out + '/events', exist_ok=True); os.makedirs(a.out + '/localisation', exist_ok=True); os.makedirs(a.out + '/focus', exist_ok=True)
    head = f'# Written by focus_tool.py from {os.path.basename(a.tree)}: change that file, not this one\n'
    open(f'{a.out}/decisions/foc_{tid}.txt', 'w').write(head + 'political_decisions = {\n' + ''.join(f'\t{n} = {{\n{script(b, 2)}\t}}\n' for n, b in dec) + '}\n')
    open(f'{a.out}/events/foc_{tid}.txt', 'w').write(head + ''.join('country_event = {\n' + script(b, 1) + '}\n\n' for b in evs))
    open(f'{a.out}/focus/{tid}_modifiers.txt', 'w').write(''.join(f'{n} = {{\n{script(b, 1)}}}\n' for n, b in mods))
    lay = f'# place, picture and links of every box. Moving a box here needs no new scenario\ntree {tid} {y0} {y1}\n'
    for f in order:
        lay += f'focus {f.name} {f.x} {f.y} icon {f.icon} days {f.days}\n'
        if f.after: lay += '\tafter ' + ' '.join(F[o].name for o in f.after) + '\n'
        for g in f.any: lay += '\tany ' + ' '.join(F[o].name for o in g) + '\n'
        if f.ex: lay += '\texcludes ' + ' '.join(F[o].name for o in f.ex) + '\n'
        for k in ('reveal', 'hint'):
            if get(f.b, k): lay += f'\t{k} ' + ' '.join(v for kk, v in get(f.b, k) if kk == 'has_country_flag') + '\n'
        if f.rev: lay += f'\treviews {get(f.rev, "every")} {get(f.rev, "times")} {get(f.b, "result_if_kept")}\n'
        if get(f.b, 'settled_if'): lay += '\tsettles\n'
    open(f'{a.out}/focus/{tid}_layout.txt', 'w').write(lay)
    if a.texts:
        t = dict(texts)
        for f in order:
            n = texts[f.name + '_title']; t[f.name + '_done'] = n; t[f.name + '_run'] = n + ' (under way)'; t[f.name + '_upkeep'] = n
        t[busy] = 'Another project is under way'
        t.setdefault('foc_stopped_ok', 'So be it.')
        open(f'{a.out}/localisation/00_foc_{tid}.csv', 'wb').write(('CODE;ENGLISH;X\r\n' + ''.join(f'{k};{v};X\r\n' for k, v in t.items())).encode('cp1252', 'replace'))
    for w in warnings: print('note:', w)
    print(f'{len(order)} focuses, {len(dec)} decisions, {len(evs)} events ({first}-{ai0 + len(groups) - 1}), {len(mods)} modifiers')
    rows = max(f.y for f in order) + 1
    for y in range(rows): print('  '.join(f'[{f.id}]' for f in sorted((f for f in order if f.y == y), key=lambda f: f.x)))

def fail(errors):
    print(f'{len(errors)} problem(s), nothing was written:'); [print(' -', e) for e in errors]; sys.exit(1)
main()
