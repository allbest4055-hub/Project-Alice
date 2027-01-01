"""Stories for a focus tree, in a format meant to be read (see nicholas/serfdom.story). focus_tool.py compiles them together with the tree.

slot NAME / " FLAG: words" / " else: words"      words that depend on a flag; before the first event they serve all, inside an event only that one
event ID NAME        events with one name are versions of one scene, chosen by their "if"
title, picture       one line each
when date Y.M to Y.M | when meter NAME           starts by itself; without it somebody has to call it with story = { NAME DAYS }
if CONDITIONS        script; for "when date" a condition, for versions the choice
now EFFECTS          happens at once, before the player answers
text                 the paragraphs up to the first option
option WORDS / " do EFFECTS" / " say WORDS"      the first option is taken after 30 days without an answer
when council FACTION PERCENT                      a faction that holds so many seats and does not govern; not more often than every five years
silent ID NAME / when tick YEAR STEP / if / do   something that happens every STEP years
silent ID NAME / when once / if / do             once, as soon as the condition holds. With a title it is told in the news, with the
silent ID NAME / when whenever ...               the same, every time the condition holds again while the tree lasts. Only the first is told
of DECISION ...                                  factions it moves; these decisions show the same line before they are taken"""
import re

class Event: pass

def load(path, parse, tokens, errors):
    def code(s, where):
        try: return parse(tokens(s))[0]
        except (SystemExit, IndexError) as x: errors.append(f'{where}: {x}'); return []
    common, events, e, o, slot, in_text = {}, [], None, None, None, False
    for n, l in enumerate(open(path, encoding='utf-8'), 1):
        l = l.rstrip('\r\n'); where = f'{path.split("/")[-1]} line {n}'
        if l.startswith('#'): continue
        if ';' in l: errors.append(f'{where}: a text may not contain ";"')
        word, _, rest = l.strip().partition(' ')
        if slot is not None and l.startswith(' ') and not in_text:
            k, s, v = l.strip().partition(': ')
            if not s: errors.append(f'{where}: FLAG: words expected')
            slot.append((k, v)); continue
        if not l.startswith(' '):
            slot = None
            if word == 'slot' and not in_text: slot = (e.slots if e else common).setdefault(rest, []); continue
            if word in ('event', 'silent') and re.match(r'\d+ [a-z_0-9]+$', rest):
                e = Event(); e.id, e.name = int(rest.split()[0]), rest.split()[1]; e.silent = word == 'silent'; e.where = where
                e.title = e.picture = ''; e.when = None; e.cond = []; e.now = []; e.text = []; e.options = []; e.slots = {}; e.do = []; e.of = []; e.say = ''
                events.append(e); o = None; in_text = False; continue
            if word == 'option' and e: o = Event(); o.words = rest; o.do = []; o.say = ''; e.options.append(o); in_text = False; continue
            if in_text: e.text.append(l); continue
            if not l.strip(): continue
            if e is None: errors.append(f'{where}: nothing has begun yet')
            elif l == 'text': in_text = True
            elif word == 'title': e.title = rest
            elif word == 'picture': e.picture = rest
            elif word == 'when': e.when = rest.split()
            elif word == 'of': e.of = rest.split()
            elif word == 'if': e.cond += code(rest, where)
            elif word == 'now': e.now += code(rest, where)
            else: errors.append(f'{where}: what is "{word}"?')
        elif in_text: errors.append(f'{where}: a line of a text begins with a space')
        elif word == 'do' and (o or e and e.silent): (o or e).do.extend(code(rest, where))
        elif word == 'say' and (o or e and e.silent): (o or e).say = rest
        else: errors.append(f'{where}: what is "{word}"?')
    for e in events:
        e.slots = {**common, **e.slots}
        t = e.text
        while t and not t[-1]: t.pop()
        e.text = '\\n'.join(t)
        if e.silent: continue
        if not (e.title and e.picture and e.text and e.options): errors.append(f'{e.name}: title, picture, text and an option are needed')
        for s in re.findall(r'\{(\w+)\}', e.text):
            if s not in e.slots: errors.append(f'{e.name}: no slot "{s}"')
        if e.when and e.when[0] not in ('date', 'meter', 'council'): errors.append(f'{e.name}: when {e.when[0]}?')
    ids = [e.id for e in events]
    for i in set(ids):
        if ids.count(i) > 1: errors.append(f'event {i} is there twice')
    return events

def versions(e):
    """[(conditions, text)] for the slots it uses. All its slots ask about the same flags"""
    used = [e.slots[s] for s in re.findall(r'\{(\w+)\}', e.text)]
    flags = list(dict.fromkeys(f for s in used for f, _w in s if f != 'else'))
    out = []
    for f in flags + ['else']:
        text = re.sub(r'\{(\w+)\}', lambda m: dict(e.slots[m[1]]).get(f, dict(e.slots[m[1]]).get('else', '')), e.text)
        c = [('has_country_flag', f)] if f != 'else' else [('NOT', [('has_country_flag', g)]) for g in flags]
        out.append((c, text))
    return out
