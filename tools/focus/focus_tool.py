#!/usr/bin/env python3
"""focus_tool.py TREE.txt OUT_MOD_FOLDER [--texts TREE.csv] [--story TREE.story]
Turns one readable focus tree into ordinary Victoria 2 script (decisions, events, modifiers), a layout file for the
window and texts. Writes nothing if anything is wrong with the tree."""
import re, sys, os, argparse, datetime
import story as stories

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
# dates are months: 1841.7 is July 1841, and an end counts to the last day of its month
def month(s, end=False):
    m = re.fullmatch(r'(\d{4})(?:\.(\d{1,2}))?', s or '')
    if not m or not 1 <= int(m[2] or 1) <= 12: raise ValueError(s)
    return int(m[1]), int(m[2]) if m[2] else (12 if end else 1)
def following(d): return (d[0] + 1, 1) if d[1] == 12 else (d[0], d[1] + 1)
def since(d): # that month has begun
    if d[1] == 1: return [('year', str(d[0]))]
    return [('OR', [('year', str(d[0] + 1)), ('AND', [('year', str(d[0])), ('month', str(d[1]))])])]
first_day = lambda d: datetime.date(d[0], d[1], 1)
last_day = lambda d: first_day(following(d)) - datetime.timedelta(1)
KINDS = ('trouble', 'setback', 'lasting')

class Focus: pass

def main():
    ap = argparse.ArgumentParser(); ap.add_argument('tree'); ap.add_argument('out'); ap.add_argument('--texts'); ap.add_argument('--story', nargs='+', default=[]); ap.add_argument('--also', nargs='+', default=[], help='event files of the same mod, to check numbers and calls')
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
    known = {'id','at','icon','days','cost','while_running','needs','after','after_any','excludes','reveal','hint','settled_if','cancel_if','reviews','result','result_if_kept','result_otherwise','remember','ai','start','era','opens','closes','by','missed','late','unless','penalty'}
    eras = []
    for b in every(tree, 'era'):
        e = Focus(); e.id = get(b, 'id'); e.name = f'foc_{tid}_era_{e.id}'
        try: e.a, e.z = month(get(b, 'from')), month(get(b, 'until'), True)
        except ValueError as x: raise SystemExit(f'era {e.id}: bad date {x}')
        if a.texts and e.name not in texts: errors.append(f'era {e.id}: text {e.name} is missing')
        eras.append(e)
    branches = [(get(b, 'id'), [int(v) for v in words(get(b, 'columns'))]) for b in every(tree, 'branch')]
    for i, _c in branches:
        if a.texts and f'foc_{tid}_branch_{i}' not in texts: errors.append(f'branch {i}: text foc_{tid}_branch_{i} is missing')
    extra = get(tree, 'modifiers', [])
    # a question the country has to answer: meters that run from 0 to a breaking point, and what we can do about them between the projects
    question = get(tree, 'question'); meters = {}; acts = []
    for b in every(question or [], 'meter'):
        m = Focus(); m.id = get(b, 'id'); m.start, m.breaks = int(get(b, 'start', '0')), int(get(b, 'breaks', '10')); m.name = f'foc_{tid}_m_{m.id}'; meters[m.id] = m
        for s in ('', '_tt', '_breaks') + tuple(f'_{i}' for i in range(6)):
            if a.texts and m.name + s not in texts: errors.append(f'meter {m.id}: text {m.name}{s} is missing')
    for b in every(question or [], 'action'):
        c = Focus(); c.b = b; c.id = get(b, 'id'); c.name = f'foc_{tid}_act_{c.id}'; acts.append(c)
        for s in ('_title', '_desc'):
            if a.texts and c.name + s not in texts: errors.append(f'action {c.id}: text {c.name}{s} is missing')
    if question and a.texts:
        for s in ('', '_tt'):
            if f'foc_{tid}_question{s}' not in texts: errors.append(f'text foc_{tid}_question{s} is missing')
    # the council: every faction is an ideology of the game, and its seats are the seats of the upper house
    factions = {}
    for b in every(question or [], 'faction'):
        c = Focus(); c.id, c.ideology, c.color = get(b, 'id'), get(b, 'ideology'), get(b, 'color'); c.outside = get(b, 'outside') == 'yes'; c.name = f'foc_{tid}_f_{c.id}'; factions[c.id] = c
        for s in ('', '_tt'):
            if a.texts and c.name + s not in texts: errors.append(f'faction {c.id}: text {c.name}{s} is missing')
    if factions and a.texts:
        for s in (f'foc_{tid}_council', f'foc_{tid}_council_tt', 'foc_gains_word', 'foc_loses_word', 'foc_cities_word', 'foc_fulfils_word', 'foc_may_fulfil_word', 'foc_already_word'):
            if s not in texts: errors.append(f'text {s} is missing')
    told = [e for s in a.story for e in stories.load(s, parse, tokens, errors)]
    for i in {e.id for e in told if sum(o.id == e.id for o in told) > 1}: errors.append(f'event {i} is there twice')
    scenes = {}
    for e in told: scenes.setdefault(e.name, []).append(e)
    def at(m, v): return ('check_variable', [('which', m.name), ('value', str(int(v) - m.start))]) # the variable begins at 0, the meter at its start
    def move(b):
        r = []
        for k, v in b:
            if k not in meters: errors.append(f'no meter "{k}"'); continue
            m = meters[k]; v = int(v); r.append(('change_variable', [('which', m.name), ('value', str(v))]))
            if v > 0: r.append(('if', [('limit', [at(m, m.breaks)]), ('set_variable', [('which', m.name), ('value', str(m.breaks - m.start))])]))
            if v < 0: r.append(('if', [('limit', [('NOT', [at(m, 0)])]), ('set_variable', [('which', m.name), ('value', str(-m.start))])]))
        return r
    def seat(b): # {faction: seats}
        r = {}
        for k, v in b:
            if k not in factions: errors.append(f'no faction "{k}"')
            else: r[k] = int(v)
        if sum(v for k, v in r.items() if not factions[k].outside): errors.append(f'seats {r}: what one faction gains another must lose')
        return r
    def sit(b): # the seats of today, and what the yearly count adds again. The gains first, as the engine then makes the others smaller
        r, now, over = [], [], 0 # the engine makes the house a hundred again after every step, so each step is measured by what the house is then
        for k, v in sorted(seat(b).items(), key=lambda x: -x[1]):
            f = factions[k]
            if not v: continue
            if f.outside: now.append(('any_pop', [('limit', [('OR', [('type', t) for t in ('clerks', 'clergymen', 'craftsmen')])]), ('ideology', [('value', f.ideology), ('factor', '%g' % (0.03 * v))])])); continue
            r.append(('change_variable', [('which', 'foc_seats_' + f.ideology), ('value', str(v))]))
            now.append(('upper_house', [('ideology', f.ideology), ('value', '%.5g' % (v / (100 + over)))])); over += v
        return r + ([('hidden_tooltip', now)] if now else [])
    def seats(b): # {faction: change}, for the words
        r = {}
        for k, v in b or []:
            for i, c in (seat(v) if k == 'seats' else seats(get(RAW.get(v, []), 'result')) if k == 'complete' else {}).items(): r[i] = r.get(i, 0) + c
        return r
    def house(b):
        s = seats(b); n = lambda c: ('\u00a7G+' if c > 0 else '\u00a7R') + f'{c}\u00a7!'; t = lambda i: f'\u00a7{factions[i].color}{texts.get(factions[i].name, i)}\u00a7!'
        r = []
        for word, side in (('foc_gains_word', 1), ('foc_loses_word', -1)):
            x = ', '.join(f'{t(i)} {n(c)}' for i, c in s.items() if c * side > 0 and not factions[i].outside)
            if x: r.append(texts.get(word, '') + ' ' + x)
        for i, c in s.items():
            if c and factions[i].outside: r.append(f'{texts.get("foc_cities_word", "")} {t(i)} {n(c)}')
        return '\\n'.join(r)
    def moves(b): # {meter: change}, for the words
        r = {}
        for k, v in b or []:
            if k == 'meter':
                for i, c in v: r[i] = r.get(i, 0) + int(c)
            elif k == 'complete':
                for i, c in moves(get(RAW.get(v, []), 'result')).items(): r[i] = r.get(i, 0) + c
        return r
    def spoken(b):
        return '\\n'.join(x for x in [angers(b), house(b)] if x)
    def angers(b):
        return '\\n'.join(f'{texts.get(meters[i].name, i)}: {texts.get("foc_meter_word", "anger")} ' + ('\u00a7R+' if c > 0 else '\u00a7G') + f'{c}\u00a7!' for i, c in moves(b).items() if c and i in meters)
    RAW = {}; called = set()
    def expand(b, depth=0):
        r = []
        if depth > 12: errors.append('effects that call each other in a circle'); return r
        for k, v in b or []:
            if k == 'meter': r += move(v)
            elif k == 'seats': r += sit(v)
            elif k == 'meter_at':
                for i, c in v:
                    if i in meters: r.append(at(meters[i], c))
                    else: errors.append(f'meter_at: no meter "{i}"')
            elif k == 'story':
                w = words(v); called.add(w[0]); days = w[1] if len(w) > 1 else '1'
                if w[0] not in scenes: errors.append(f'no story "{w[0]}"'); continue
                for e in scenes[w[0]]:
                    for c, _t, i in e.versions:
                        go = ('country_event', [('id', str(i)), ('days', days)]); cond = e.cond + c
                        r.append(('if', [('limit', expand(cond)), go]) if cond else go)
            elif k in ('complete', 'forced'): # at once by the story, with its result and instead of a rival that only runs; or by somebody else
                if v not in F: errors.append(f'{k}: no focus "{v}"'); continue
                rivals = [F[o] for o in F[v].ex if o in F] if k == 'complete' else []
                # whoever runs gives the slot back, and its old clock finds nothing to finish. A project that has nothing to do with it goes on
                stop = [('if', [('limit', FLAG(g.name + '_run')), ('clr_country_flag', g.name + '_run'), ('clr_country_flag', f'foc_{tid}_busy')] + ([('remove_country_modifier', g.name + '_upkeep')] if get(g.b, 'while_running') else []))
                    for g in [F[v]] + rivals]
                open_ = [('NOT', [('has_country_flag', g.name + '_done')]) for g in [F[v]] + rivals]
                if k == 'forced': r.append(('if', [('limit', open_)] + stop + [('set_country_flag', F[v].name + '_done'), ('set_country_flag', F[v].name + '_forced')])); continue
                r.append(('if', [('limit', open_)] + stop + [('set_country_flag', F[v].name + '_done')]
                    + [('set_country_flag', w) for w in words(get(RAW[v], 'remember', []))] + expand(get(RAW[v], 'result', []), depth + 1)))
            else: r.append((k, expand(v, depth) if isinstance(v, list) else v))
        return r
    F = {}
    for b in every(tree, 'focus'):
        f = Focus(); f.b = b; f.id = get(b, 'id')
        for k, _v in b:
            if k not in known: errors.append(f'{f.id}: unknown entry "{k}"')
            elif k != 'after_any' and len(every(b, k)) > 1: errors.append(f'{f.id}: "{k}" is there twice')
        if not re.fullmatch(r'[a-z][a-z0-9_]*', f.id or ''): errors.append(f'bad id "{f.id}"')
        if f.id in F: errors.append(f'{f.id}: used twice')
        f.name = f'foc_{tid}_{f.id}'; f.x, f.y = (int(v) for v in words(get(b, 'at', [(None,'0'),(None,'0')])))
        f.icon = int(get(b, 'icon', '0')); f.days = int(get(b, 'days', '0'))
        f.after = words(get(b, 'after', [])); f.any = [words(v) for v in every(b, 'after_any')]; f.ex = words(get(b, 'excludes', []))
        f.rev = get(b, 'reviews'); F[f.id] = f
        e = next((e for e in eras if e.id == get(b, 'era')), None); f.era = eras.index(e) if e else -1
        if eras and not e: errors.append(f'{f.id}: no such era "{get(b, "era")}"')
        try:
            f.a = month(get(b, 'opens')) if get(b, 'opens') else e.a if e else (y0, 1)
            f.due = month(get(b, 'by'), True) if get(b, 'by') else None
            f.z = f.due or (month(get(b, 'closes'), True) if get(b, 'closes') else e.z if e else (y1 - 1, 12))
        except ValueError as x: errors.append(f'{f.id}: bad date {x}'); f.a, f.z, f.due = (y0, 1), (y1 - 1, 12), None
        f.kind = get(b, 'penalty', 'trouble'); f.missed = get(b, 'missed'); f.late = get(b, 'late')
    order = list(F.values())
    # one script event for every version of a story; the further ones take the numbers after the last
    free = max([e.id for e in told], default=0) + 1
    for e in told:
        e.versions = [([], '', e.id)]
        if not e.silent:
            e.versions = []
            for n, (c, t) in enumerate(stories.versions(e)): e.versions.append((c, t, e.id if n == 0 else free)); free += n > 0
    RAW.update({f.id: f.b for f in order})
    for f in order: f.b = [(k, expand(v) if k in ('start', 'result', 'result_if_kept', 'result_otherwise', 'missed', 'late', 'needs', 'unless', 'reveal') and isinstance(v, list) else v) for k, v in f.b]
    for f in order: f.missed = get(f.b, 'missed'); f.late = get(f.b, 'late')
    for f in order:
        f.ev = first + 10 * order.index(f)
        if f.days < 1: errors.append(f'{f.id}: days missing')
        if f.a >= following(f.z): errors.append(f'{f.id}: closes before it opens')
        rivals = [F[o] for o in f.ex if o in F]
        f.leads = not any(r.due and order.index(r) < order.index(f) for r in rivals) # one of several rivals speaks for all
        if f.due:
            if get(f.b, 'closes'): errors.append(f'{f.id}: "by" and "closes" together')
            if f.kind not in KINDS: errors.append(f'{f.id}: penalty must be one of {", ".join(KINDS)}')
            if (last_day(f.due) - first_day(f.a)).days < f.days: errors.append(f'{f.id}: cannot be finished between its opening and its deadline')
            for r in rivals:
                if r.due != f.due: errors.append(f'{f.id} and {r.id} are rivals and must have the same deadline')
            if f.leads:
                if not f.missed: errors.append(f'{f.id}: a deadline without "missed"')
                if f.missed and not f.late and f.kind != 'trouble': errors.append(f'{f.id}: a {f.kind} needs its own "late", for a project that is finished after the day')
                f.tells = any(k == 'story' or isinstance(v, list) and any(x == 'story' for x, _y in v) for k, v in get(RAW[f.id], 'missed', []))
                for s in (('penalty',) if f.tells else ('missed_text', 'penalty')) + (('late_text',) if f.late else ()):
                    if a.texts and f'{f.name}_{s}' not in texts: errors.append(f'{f.id}: text {f.name}_{s} is missing')
            elif f.missed or f.late or get(f.b, 'unless'): errors.append(f'{f.id}: "missed", "late" and "unless" belong to its rival, which comes first')
        elif f.missed or f.late or get(f.b, 'unless') or get(f.b, 'penalty'): errors.append(f'{f.id}: a penalty without a deadline ("by")')
        for o in f.after + f.ex + [w for g in f.any for w in g]:
            if o not in F: errors.append(f'{f.id}: unknown focus "{o}"')
        for o in f.ex:
            if o in F and f.id not in F[o].ex: errors.append(f'{f.id} excludes {o}, but {o} does not exclude {f.id}')
        for o in f.ex:
            if o in F and any(x != f.id and x not in F[o].ex for x in f.ex if x != o): errors.append(f'{f.id}: its rivals must all exclude each other')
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
    # can a player who always takes the most urgent focus meet every deadline? (of rivals the first; hidden ones are left out)
    path, gone = [], set()
    for f in order:
        if f.id in gone or get(f.b, 'reveal'): continue
        path.append(f); gone.update(f.ex)
    on_path = {f.id for f in path}
    def before(f): return [o for o in f.after if o in on_path] + [next(o for o in g if o in on_path) for g in f.any if any(o in on_path for o in g)]
    must = {}
    def latest(f): # the day it must be done, its own or because of what waits for it
        if f.id not in must:
            must[f.id] = min([last_day(f.z)] + [latest(o) - datetime.timedelta(o.days) for o in path if f.id in before(o)])
        return must[f.id]
    now, left, plan = min(first_day(f.a) for f in order), list(path), []
    while left:
        ready = [f for f in left if all(o not in {x.id for x in left} for o in before(f))]
        can = [f for f in ready if first_day(f.a) <= now]
        if not can: now = min(first_day(f.a) for f in ready); continue
        f = min(can, key=latest); left.remove(f); begun = now; now += datetime.timedelta(f.days); plan.append((begun, f))
        if f.due and now > last_day(f.due): errors.append(f'{f.id}: even the most hurried player is done only on {now}, after its deadline')
        elif begun > last_day(f.z): warnings.append(f'{f.id}: no time is left for it before {last_day(f.z)}')
    for n, e in enumerate(eras):
        mine = [f for f in path if f.era == n]; need = sum(f.days for f in mine); have = (last_day(e.z) - first_day(e.a)).days + 1
        print(f'{e.id}: {len(mine)} focuses on a path, {need} of {have} days, {have - need} to spare')
    for f in order:
        for o in f.after:
            if F[o].z < f.z and not get(F[o].b, 'reveal'): warnings.append(f'{f.id} can never begin if {o} is not done by {F[o].z[0]}.{F[o].z[1]}')
        for g in f.any:
            z = max(F[o].z for o in g)
            if z < f.z: warnings.append(f'{f.id} can never begin if none of {", ".join(g)} is done by {z[0]}.{z[1]}')
    remembered = [r for f in order for r in words(get(f.b, 'remember', []))]
    alltext = open(a.tree, encoding='utf-8').read()
    for r in set(remembered):
        if len(re.findall(r'\b%s\b' % re.escape(r), alltext)) < 3: warnings.append(f'"{r}" is remembered, but fewer than two places in this tree read it')
    if len(order) * 10 > 960: errors.append('too many focuses for one id range')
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
        if spend > 0: r.append(('money', '%.10g' % spend))
        return r + get(f.b, 'needs', [])
    def in_time(f): return since(f.a) + NOT(since(following(f.z)))
    def allow(f): return in_time(f) + order_rules(f) + get(f.b, 'reveal', []) + needs(f)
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
        if f.due:
            l = f if f.leads else next(F[o] for o in f.ex if F[o].leads)
            u = get(l.b, 'unless')
            r.append(('if', [('limit', since(following(f.due)) + (NOT([('AND', u)]) if u else []))] + [('set_country_flag', f.name + '_late')] + (l.late or l.missed)))
        good = get(f.b, 'result', [])
        if not f.rev: return r + good
        kept = [('check_variable', [('which', f.name + '_kept'), ('value', get(f.b, 'result_if_kept'))])]
        r.append(('if', [('limit', kept)] + [('set_country_flag', f.name + '_kept')] + good))
        r.append(('if', [('limit', [('NOT', kept)])] + [('set_country_flag', f.name + '_lapsed')] + get(f.b, 'result_otherwise', [])))
        return r
    window = owner + [('year', str(y0))]
    for f in order:
        dec.append((f.name, [('potential', owner + [('ai', 'no')] + in_time(f) + [('NOT', [('has_country_flag', f.name + '_done')]), ('NOT', [('has_country_flag', f.name + '_run')])] + order_rules(f) + get(f.b, 'reveal', [])),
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
                ('trigger', owner + FLAG(f.name + '_run') + c), ('mean_time_to_happen', [('days', '1')]), ('immediate', clear(f)), ('option', [('name', '"foc_stopped_ok"')])])
        if f.due and f.leads:
            group = [f] + [F[o] for o in f.ex if F[o].due]
            over = owner + since(following(f.due)) + [('NOT', [('has_country_flag', g.name + s)]) for g in group for s in ('_done', '_run', '_missed', '_void')]
            u = get(f.b, 'unless')
            evs.append([('id', str(f.ev + 3)), ('title', f'"{f.name}_missed_title"')] + ([] if f.tells else [('desc', f'"{f.name}_missed_text"'), ('picture', '"Administration"')]) + [
                ('trigger', over + get(f.b, 'reveal', []) + (NOT([('AND', u)]) if u else [])), ('mean_time_to_happen', [('days', '1')]),
                ('immediate', [('set_country_flag', g.name + '_missed') for g in group] + (f.missed if f.tells else []))] # at once: the player may leave the news lying for a month
                + ([] if f.tells else [('option', [('name', '"foc_missed_ok"')] + f.missed)]))
            if u:
                evs.append([('id', str(f.ev + 4)), ('title', f'"{f.name}_void"'), ('trigger', over + u), ('mean_time_to_happen', [('days', '1')]),
                    ('immediate', [('set_country_flag', g.name + '_void') for g in group])])
                dec.append((f.name + '_unless', [('potential', owner + u), ('allow', [('always', 'no')]), ('effect', [('prestige', '0')]), ('ai_will_do', [('factor', '0')])]))
        w = get(f.b, 'while_running')
        if w: mods.append((f.name + '_upkeep', w + [('icon', '6')]))
    ends = [(k, get(v, 'ends_if')) for k, v in extra if get(v, 'ends_if')]
    for n, (k, cond) in enumerate(ends): # some burdens go by themselves when their reason does
        evs.append([('id', str(first + 980 + n)), ('title', f'"foc_{tid}_{k}_ends"'), ('trigger', owner + [('has_country_modifier', f'foc_{tid}_{k}')] + cond), ('mean_time_to_happen', [('days', '1')]),
            ('immediate', [('remove_country_modifier', f'foc_{tid}_{k}')])])
    # the story
    st_ev, st_text, ties, others = [], {}, [], set()
    def opening(e, i): # what makes it come by itself
        if not e.when: return [('is_triggered_only', 'yes')]
        once = f'foc_{tid}_s_{e.name}'
        if e.when[0] == 'date':
            try: first_m, last_m = month(e.when[1]), month(e.when[3], True)
            except (ValueError, IndexError): errors.append(f'{e.name}: when date Y.M to Y.M'); return []
            return [('trigger', owner + since(first_m) + NOT(since(following(last_m))) + NOT(FLAG(once)) + expand(e.cond)), ('mean_time_to_happen', [('days', '1')])]
        if e.when[0] == 'council':
            if len(e.when) != 3 or e.when[1] not in factions: errors.append(f'{e.name}: when council FACTION PERCENT'); return []
            f = factions[e.when[1]]
            return [('trigger', owner + [('year', str(y0 + 1)), ('NOT', [('year', str(y1))]), ('upper_house', [('ideology', f.ideology), ('value', '%g' % (int(e.when[2]) / 100))]), ('NOT', [('ruling_party_ideology', f.ideology)]), ('NOT', [('has_country_modifier', f'foc_{tid}_council_asked')])] + expand(e.cond)), ('mean_time_to_happen', [('days', '60')])]
        if e.when[1] not in meters: errors.append(f'{e.name}: no meter "{e.when[1]}"'); return []
        return [('trigger', owner + [at(meters[e.when[1]], meters[e.when[1]].breaks)] + NOT(FLAG(once)) + expand(e.cond)), ('mean_time_to_happen', [('days', '1')])]
    for e in told:
        once = f'foc_{tid}_s_{e.name}'
        if e.silent and e.when in (['once'], ['whenever']):
            st_ev.append([('id', str(e.id)), ('title', f'"foc_{tid}_st_{e.name}"'), ('trigger', owner + (NOT(FLAG(once)) if e.when == ['once'] else NOT([('year', str(y1))])) + expand(e.cond)), ('mean_time_to_happen', [('days', '1')]), ('immediate', [('set_country_flag', once)] + expand(e.do))])
            if e.title:
                may = [v for k, v in e.do if k == 'complete' and v in F] + [v for k, x in e.do if k == 'if' for kk, v in x if kk == 'complete' and v in F]
                sure = len(may) < 2
                done = [texts.get('foc_fulfils_word' if sure else 'foc_may_fulfil_word', '') + ' ' + ', '.join(f'\u00a7Y{texts.get(F[v].name + "_title", v)}\u00a7!' for v in may)] if may else []
                open_do = [x for x in e.do if sure or x[0] != 'complete']
                short = [x for x in [e.say, spoken(open_do)] if x] + done
                st_text[once + '_line'] = '\\n'.join(short); st_text[once + '_tt'] = '\\n'.join([f'\u00a7Y{e.title}\u00a7!'] + short); ties.append((once, e.of))
            continue
        if e.silent:
            y, step = int(e.when[1]), float(e.when[2]); i2 = free; free += 1
            again = [('if', [('limit', NOT([('year', str(y1))]) + expand(e.cond))] + expand(e.do) + [('country_event', [('id', str(i2)), ('days', str(round(365 * step)))])])]
            st_ev.append([('id', str(e.id)), ('title', f'"foc_{tid}_st_{e.name}"'), ('trigger', owner + [('year', str(y))] + NOT(FLAG(once))), ('mean_time_to_happen', [('days', '1')]), ('immediate', [('set_country_flag', once)] + again)])
            st_ev.append([('id', str(i2)), ('title', f'"foc_{tid}_st_{e.name}"'), ('is_triggered_only', 'yes'), ('immediate', again)])
            continue
        if not e.when and e.name not in called: warnings.append(f'nobody calls the story "{e.name}"')
        for c, text, i in e.versions:
            if e.when and c: errors.append(f'{e.name}: a scene that comes by itself cannot have versions'); break
            T = f'FOC{i}'
            ev = [('id', str(i)), ('title', f'"{T}_T"'), ('desc', f'"{T}_D"'), ('picture', e.picture if e.picture[0] == '"' else f'"cna_rus_{e.picture}"')] + opening(e, i)
            by_council = e.when and e.when[0] == 'council'
            if e.when or e.now: ev.append(('immediate', ([('hidden_tooltip', [('add_country_modifier', [('name', f'foc_{tid}_council_asked'), ('duration', '1825')])])] if by_council else [('set_country_flag', once)] if e.when else []) + expand(e.now)))
            st_text[T + '_T'] = e.title; st_text[T + '_D'] = text
            for n, o in enumerate(e.options):
                name = f'{T}_{"ABCDE"[n]}'
                ev.append(('option', [('name', f'"{name}"')] + (expand(o.do) or [('prestige', '0')]) + ([('clr_country_flag', once)] if e.when and e.when[0] == 'meter' else [])))
                st_text[name] = o.words
                before_it = spoken(e.now); words_of = [w for w in (o.say, spoken(o.do), texts.get('foc_already_word', '') + '\\n' + before_it if before_it else '') if w]
                if words_of: st_text[name + '_tt'] = '\\n'.join(words_of)
            st_ev.append(ev)
    for c in acts: # between the projects; one a year
        rest = f'foc_{tid}_act_rest'
        dec.append((c.name, [('potential', owner + [('year', str(y0)), ('NOT', [('year', str(y1))])] + expand(get(c.b, 'while', []))),
            ('allow', [('NOT', [('has_country_modifier', rest)])] + ([('money', '%.10g' % -float(get(get(c.b, 'cost', []), 'treasury', '0')))] if get(get(c.b, 'cost', []), 'treasury') else [])),
            ('effect', get(c.b, 'cost', []) + expand(get(c.b, 'effect', [])) + [('add_country_modifier', [('name', rest), ('duration', '365')])]),
            ('ai_will_do', expand(get(c.b, 'ai', [('factor', '0')])))]))
    numbers = [get(e, 'id') for e in st_ev] # every number once, and every call finds its event
    for p in a.also:
        for k, e in parse(tokens(open(p, encoding='cp1252').read()))[0]:
            if isinstance(e, list) and get(e, 'id'): numbers.append(get(e, 'id')); others.add(get(e, 'id'))
    for i in {x for x in numbers if numbers.count(x) > 1}: errors.append(f'event {i} is there twice')
    if errors: fail(errors)
    dec.append((f'foc_{tid}_cancel', [('potential', owner + [('ai', 'no')] + FLAG(busy)), ('allow', [('always', 'yes')]),
        ('effect', [('clr_country_flag', busy)] + [x for f in order for x in clear(f) if x[1] != busy]), ('ai_will_do', [('factor', '0')])]))
    # the ai: one decision, then an event with one weighted option per focus; at most 11 can be open at once in a group
    urgent = sorted(order, key=lambda f: (f.z, not f.due)) if eras else order
    groups = [urgent[i:i+11] for i in range(0, len(order), 11)]
    ai0 = first + 10 * len(order)
    y_end = eras[-1].z[0] + 1 if eras else y1
    open_any = [('AND', NOT(FLAG(f.name + '_done')) + allow(f)) for f in order]
    dec.append((f'foc_{tid}_ai', [('potential', owner + [('ai', 'yes'), ('year', str(y0)), ('NOT', [('year', str(y_end))]), ('NOT', [('has_country_flag', busy)])]), ('allow', [('OR', open_any)]),
        ('effect', [('if', [('limit', [('OR', [('AND', NOT(FLAG(f.name + '_done')) + allow(f)) for f in g])]), ('country_event', [('id', str(ai0 + i)), ('days', str(i))])]) for i, g in enumerate(groups)] if len(groups) > 1 else [('country_event', [('id', str(ai0)), ('days', '0')])]),
        ('ai_will_do', [('factor', '1')])]))
    for i, g in enumerate(groups):
        opts = [('option', [('name', '"foc_ai_wait"'), ('ai_chance', [('factor', '0')])])]
        for f in g:
            w = get(f.b, 'ai', [('factor', '10')])
            if f.due: # hurry when the day comes near
                d = last_day(f.due) - datetime.timedelta(f.days + 270); w = w + [('modifier', [('factor', '5')] + since((d.year, d.month)))]
            blocked = [('modifier', [('factor', '0')] + NOT([('AND', NOT(FLAG(f.name + '_done')) + NOT(FLAG(f.name + '_run')) + allow(f))]))]
            opts.append(('option', [('name', f'"{f.name}_title"')] + start(f) + [('ai_chance', w + blocked)]))
        evs.append([('id', str(ai0 + i)), ('title', f'"foc_{tid}_ai"'), ('desc', f'"foc_{tid}_ai"'), ('picture', '"Administration"'), ('is_triggered_only', 'yes')] + opts)

    there = {get(e, 'id') for e in evs + st_ev} | others
    def calls(b):
        for k, v in b:
            if k in ('country_event', 'province_event'): yield get(v, 'id') if isinstance(v, list) else v
            elif isinstance(v, list): yield from calls(v)
    for i in sorted({i for x in [e for e in evs + st_ev] + [b for _n, b in dec] for i in calls(x)} - there): (errors if a.also else warnings).append(f'event {i} is called, but it is not in these files')
    if len({get(e, 'id') for e in evs + st_ev}) != len(evs) + len(st_ev): errors.append('two events have the same number')
    if errors: fail(errors)
    os.makedirs(a.out + '/decisions', exist_ok=True); os.makedirs(a.out + '/events', exist_ok=True); os.makedirs(a.out + '/localisation', exist_ok=True); os.makedirs(a.out + '/focus', exist_ok=True)
    head = f'# Written by focus_tool.py from {os.path.basename(a.tree)}: change that file, not this one\n'
    open(f'{a.out}/decisions/foc_{tid}.txt', 'w').write(head + 'political_decisions = {\n' + ''.join(f'\t{n} = {{\n{script(b, 2)}\t}}\n' for n, b in dec) + '}\n')
    open(f'{a.out}/events/foc_{tid}.txt', 'w').write(head + ''.join('country_event = {\n' + script(b, 1) + '}\n\n' for b in evs))
    mods += [(f'foc_{tid}_{k}', [(a, b) for a, b in v if a != 'ends_if']) for k, v in extra]
    if st_ev: open(f'{a.out}/events/foc_{tid}_story.txt', 'w').write(head + ''.join('country_event = {\n' + script(b, 1) + '}\n\n' for b in st_ev))
    if acts: mods.append((f'foc_{tid}_act_rest', [('icon', '11')]))
    open(f'{a.out}/focus/{tid}_modifiers.txt', 'w').write(''.join(f'{n} = {{\n{script(b, 1)}}}\n' for n, b in mods))
    lay = f'# place, picture and links of every box. Moving a box here needs no new scenario\ntree {tid} {y0} {y1}\n'
    for e in eras: lay += f'era {e.name} {e.a[0]} {e.a[1]} {e.z[0]} {e.z[1]}\n'
    for i, c in branches: lay += f'branch foc_{tid}_branch_{i} {c[0]} {c[-1]}\n'
    if question:
        lay += f'question foc_{tid}_question\n'
        for m in meters.values(): lay += f'meter {m.name} {m.start} {m.breaks}\n'
        for c in acts: lay += f'action {c.name}' + (f' {factions[get(c.b, "faction")].ideology}' if get(c.b, 'faction') else '') + '\n'
        if factions: lay += f'council foc_{tid}_council\n'
        for c in factions.values(): lay += f'faction {c.name} {c.ideology} {c.color}' + (' outside' if c.outside else '') + '\n'
        if get(question, 'goal'):
            if get(question, 'goal') not in F: errors.append('goal: no such focus')
            lay += f'goal foc_{tid}_{get(question, "goal")}\n'
        for k, d in ties: lay += ' '.join(['tie', k] + d) + '\n'
    for f in order:
        lay += f'focus {f.name} {f.x} {f.y} icon {f.icon} days {f.days}\n'
        if f.after: lay += '\tafter ' + ' '.join(F[o].name for o in f.after) + '\n'
        for g in f.any: lay += '\tany ' + ' '.join(F[o].name for o in g) + '\n'
        if f.ex: lay += '\texcludes ' + ' '.join(F[o].name for o in f.ex) + '\n'
        for k in ('reveal', 'hint'):
            if get(f.b, k): lay += f'\t{k} ' + ' '.join(v for kk, v in get(f.b, k) if kk == 'has_country_flag') + '\n'
        if f.rev: lay += f'\treviews {get(f.rev, "every")} {get(f.rev, "times")} {get(f.b, "result_if_kept")}\n'
        if get(f.b, 'settled_if'): lay += '\tsettles\n'
        lay += f'\ttime {f.a[0]} {f.a[1]} {f.z[0]} {f.z[1]} {f.era}\n'
        if f.due: lay += f'\tdeadline {f.kind} {(f if f.leads else next(F[o] for o in f.ex if F[o].leads)).name}\n'
        if any(k in ('country_event', 'province_event') or k == 'if' and any(x[0] == 'country_event' for x in v) for r in ('start', 'result', 'result_otherwise') for k, v in get(f.b, r, [])): lay += '\tevent\n'
    open(f'{a.out}/focus/{tid}_layout.txt', 'w').write(lay)
    if a.texts:
        t = dict(texts)
        for f in order:
            if spoken(get(RAW[f.id], 'result')): t[f.name + '_result'] += '\\n' + spoken(get(RAW[f.id], 'result'))
            if f.due and f.leads and spoken(get(RAW[f.id], 'missed')): t[f.name + '_penalty'] += '\\n' + spoken(get(RAW[f.id], 'missed'))
            if f.due and f.leads and f.late and spoken(get(RAW[f.id], 'late')): t[f.name + '_late_text'] += '\\n' + spoken(get(RAW[f.id], 'late'))
            n = texts[f.name + '_title']; t[f.name + '_done'] = n; t[f.name + '_run'] = n + ' (under way)'; t[f.name + '_upkeep'] = n
            if f.due:
                t[f.name + '_missed'] = n + ' (missed)'; t[f.name + '_late'] = n + ' (late)'; t[f.name + '_void'] = n + ' (no longer needed)'
                t.setdefault(f.name + '_missed_title', n)
        t[busy] = 'Another project is under way'; t.update(st_text)
        for c in acts:
            if spoken(get(c.b, 'effect')): t[c.name + '_desc'] += '\\n' + spoken(get(c.b, 'effect'))
        if acts: t[f'foc_{tid}_act_rest'] = texts.get(f'foc_{tid}_act_rest', 'The court has had its say for this year')
        t.setdefault('foc_stopped_ok', 'So be it.'); t.setdefault('foc_missed_ok', 'We shall answer for it.')
        open(f'{a.out}/localisation/00_foc_{tid}.csv', 'wb').write(('CODE;ENGLISH;X\r\n' + ''.join(f'{k};{v};X\r\n' for k, v in t.items())).encode('cp1252', 'replace'))
    for w in warnings: print('note:', w)
    if told: print(f'{len(st_ev)} story events ({min(e.id for e in told)}-{free - 1})')
    print(f'{len(order)} focuses, {len(dec)} decisions, {len(evs)} events ({first}-{ai0 + len(groups) - 1}), {len(mods)} modifiers')
    rows = max(f.y for f in order) + 1
    for y in range(rows): print('  '.join(f'[{f.id}]' for f in sorted((f for f in order if f.y == y), key=lambda f: f.x)))

def fail(errors):
    print(f'{len(errors)} problem(s), nothing was written:'); [print(' -', e) for e in errors]; sys.exit(1)
if __name__ == '__main__': main()
