"""One of the extra achievement lists (port/achievements/ra_sections.h) from a downloaded RetroAchievements set.

    python port/tools/gen_ra_section.py 19290 --set DIR --template        # port/achievements/ra_rules/19290.json to fill in
    python port/tools/gen_ra_section.py 19290 --set DIR --check           # only validate and show what would be made
    python port/tools/gen_ra_section.py 19290 --set DIR --authors "A, B"  # write the list, its badges and the atlas
    python port/tools/gen_ra_section.py --atlas                           # only rebuild the atlas (after the other badge tools)

DIR holds logros.json ({game_id, achievements: [{ID, Title, Description, Points, MemAddr, BadgeName, Flags}]}) and
badges/<BadgeName>.png. Only the official achievements (Flags 3) are taken, and only the fields named here: nothing of
an account can pass. Nothing is downloaded.

Every official achievement needs a line in ra_rules/<id>.json; there is no default, and none is invented:
    "ID": {"rule": "boss", "a": "BATTLE_AXEL_1", "who": "sora", "rank": "proud", "max_level": 1}
    "ID": {"left_out": "why it cannot be met in this game"}
    "ID": {"pending": "..."}        what --template writes; the list is not made while one is left
who: sora, riku or any (default any). rank: standard or proud, since New Game. a and b: numbers or names of the
game's own enums. The rules are RULES below (enum KhRuleKind).
40413 runs its own triggers on the cartridge's memory instead:
    "ID": {"trigger": "same-memory"}                    every byte it reads is one set 768 already reads (checked here)
    "ID": {"trigger": "verified", "how": "evidence"}    the others, once their memory was compared with the cartridge
Translations, optional: ra_rules/<id>.i18n.json, {"ID": {"es": ["title", "description"], ...}} (fr de it es ja).

Writes port/achievements/ra_sets/set_<id>.inc, badges_<id>.png and cells.inc, port/assets/achievements/badges.png
(rows 0-9 untouched) and its embedded copy. Credit goes to RetroAchievements and the set's authors.
"""
import argparse
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WARNING_ID = 101000001
SECTIONS = {40413: 'triggers', 19290: 'rules', 25006: 'rules', 21479: 'rules'}  # in atlas order
LANGS = ['fr', 'de', 'it', 'es', 'ja']  # after English, in the port's LANG_* order
MAX = 250          # KH_SECTION_MAX and the menu's 256 rows
FIRST_ROW = 10     # rows 0-9: the official set and the Re:CoM mode's own (gen_official_set.py, gen_recom_badges.py)
WHO = {'sora': 0, 'riku': 1, 'any': -1}
RANK = {'any': 0, 'standard': 1, 'proud': 2}
# name: (C kind, header with the names a and b may use, their prefix, takes b)
RULES = {
    'boss': ('KH_RULE_BOSS', 'include/btl/battle_ids.h', 'BATTLE_', False),
    'story': ('KH_RULE_STORY', None, None, False),
    'scene': ('KH_RULE_SCENE', 'include/evt/event_ids.h', 'EVENT_', False),
    'world': ('KH_RULE_WORLD', 'include/menu/world_types.h', 'WORLD_', False),
    'floor': ('KH_RULE_FLOOR', None, None, False),
    'level': ('KH_RULE_LEVEL', None, None, False),
    'max_hp': ('KH_RULE_MAXHP', None, None, False),
    'cp': ('KH_RULE_CP', None, None, False),
    'journal': ('KH_RULE_JOURNAL', 'include/menu/jiminy_records_index_data.h', 'JIMINY_RECORD_', True),
    'sleight': ('KH_RULE_SLEIGHT', 'include/player_progression.h', 'LEARNED_STOCK_', True),
    'sleights': ('KH_RULE_SLEIGHTS', None, None, False),
    'card_kind': ('KH_RULE_CARD_KIND', 'include/player_progression.h', 'OBTAINED_CARD_', True),
    'journal_pages': ('KH_RULE_JOURNAL_PAGES', None, None, True),
    'friend': ('KH_RULE_FRIEND', 'include/player_progression_types.h', 'FRIEND_FLAG_', False),
}
LIMITS = {'story': (0, 1), 'floor': (0, 12), 'level': (1, 99), 'max_hp': (80, 560), 'cp': (275, 9999),
          'sleights': (1, 72), 'journal_pages': (1, 20)}


class Problem(SystemExit):
    pass


def enums(path):
    """The constants of a game header, as the European version has them."""
    text = re.sub(r'/\*.*?\*/|//[^\n]*', '', path.read_text(encoding='utf-8'), flags=re.S)
    text = re.sub(r'#ifndef VERSION_EU\n.*?#endif', '', text, flags=re.S)
    values = {}
    for body in re.findall(r'\benum\b\s*\w*\s*\{(.*?)\}', text, flags=re.S):
        following = 0
        for item in body.split(','):
            name, _, value = (part.strip() for part in item.partition('='))
            if not name:
                continue
            if value:
                if not re.fullmatch(r'-?(0x[0-9A-Fa-f]+|\d+)', value):
                    continue
                following = int(value, 0)
            values[name] = following
            following += 1
    return values


def read_set(folder, ident):
    path = folder / 'logros.json'
    data = json.loads(path.read_text(encoding='utf-8'))
    if data.get('game_id') != ident:
        raise Problem(f'{path}: it is set {data.get("game_id")}, not {ident}')
    out, seen = [], set()
    for a in data['achievements']:
        if a.get('Flags') != 3 or int(a['ID']) >= WARNING_ID:
            continue
        item = {'id': int(a['ID']), 'points': int(a['Points']), 'title': a['Title'].strip(),
                'description': a['Description'].strip(), 'badge': str(a['BadgeName']), 'definition': a.get('MemAddr') or ''}
        where = f'achievement {item["id"]}'
        if item['id'] in seen:
            raise Problem(f'{where}: twice in the set')
        seen.add(item['id'])
        if not item['title'] or not item['description']:
            raise Problem(f'{where}: no title or description')
        if len(item['title'].encode()) > 191 or len(item['description'].encode()) > 767:
            raise Problem(f'{where}: text too long for the menu')
        if not re.fullmatch(r'\d{1,7}', item['badge']):
            raise Problem(f'{where}: badge name {item["badge"]!r}')
        out.append(item)
    if not out:
        raise Problem(f'{path}: no official achievements')
    return sorted(out, key=lambda a: a['id'])


# ---- what a trigger reads -------------------------------------------------------------------------------------------
SIZES = {' ': 2, 'H': 1, 'W': 3, 'X': 4, 'I': 2, 'J': 3, 'G': 4, 'K': 1, 'L': 1, 'U': 1,
         **dict.fromkeys('MNOPQRST', 1)}
OPERAND = re.compile(r'[dpb~]?0x([ HWXIJGKLUMNOPQRST]?)([0-9a-fA-F]+)', re.I)


def reads(definition):
    """{(pointer chain, byte address)} of a trigger; None when it uses something not known here."""
    out, chain = set(), ()
    for condition in re.split(r'_|(?<![0-9a-fA-Fx])S|(?<=[0-9a-fA-F])S(?=.)', definition):
        condition = condition.strip()
        if not condition:
            continue
        flag, _, body = condition.partition(':') if re.match(r'[A-Za-z]:', condition) else ('', '', condition)
        if re.search(r'f[A-Z]|[{}]', body):
            return None  # floats and recalled values
        here = [((m[1] or ' ').upper(), int(m[2], 16)) for m in OPERAND.finditer(body)]
        if flag.upper() == 'I':
            for size, address in here:
                out.update((chain, address + i) for i in range(SIZES[size]))
            chain = chain + (body,)
            continue
        for size, address in here:
            out.update((chain, address + i) for i in range(SIZES[size]))
        chain = ()
    return out


def official_reads():
    text = (ROOT / 'port/achievements/official_set_eu.inc').read_text(encoding='utf-8')
    known = set()
    for definition in re.findall(r'^\s*\{ \d+u, \d+u, "\d+", "([^"]*)"', text, flags=re.M):
        known |= reads(definition) or set()
    return known


# ---- the rules ------------------------------------------------------------------------------------------------------
def number(value, names, prefix, where):
    if isinstance(value, bool) or not isinstance(value, (int, str)):
        raise Problem(f'{where}: {value!r} is not a number or a name')
    if isinstance(value, int):
        return value
    if not prefix or not value.startswith(prefix) or value not in names:
        raise Problem(f'{where}: {value} is not a {prefix or "known "} name')
    return names[value]


def c_rule(rule, where):
    known = {'rule', 'a', 'b', 'who', 'rank', 'max_level', 'note'}
    if set(rule) - known or rule['rule'] not in RULES or 'a' not in rule:
        raise Problem(f'{where}: {rule}')
    kind, header, prefix, pair = RULES[rule['rule']]
    names = enums(ROOT / header) if header else {}
    a = number(rule['a'], names, prefix, where)
    b = number(rule.get('b', rule['a'] if pair else 0), names, prefix, where)
    low, high = LIMITS.get(rule['rule'], (0, 1 << 16))
    if not low <= a <= high or (pair and b < a) or (not pair and 'b' in rule):
        raise Problem(f'{where}: numbers out of range: {rule}')
    if rule['rule'] == 'boss' and a == names.get('BATTLE_SHADOW_100'):
        raise Problem(f'{where}: that battle ends the same way when it is failed; use the scene of its success')
    level = rule.get('max_level', 0)
    if rule.get('who', 'any') not in WHO or rule.get('rank', 'any') not in RANK or not 0 <= level <= 99:
        raise Problem(f'{where}: {rule}')
    return f'{{ {kind}, {a}, {b}, {WHO[rule.get("who", "any")]}, {RANK[rule.get("rank", "any")]}, {level} }}'


def sort_out(ident, items, rules):
    """(what goes in, [(achievement, reason left out)]); stops at the first thing that is not decided."""
    ids = {a['id'] for a in items}
    strange = [k for k in rules if not k.isdigit() or int(k) not in ids]
    if strange:
        raise Problem(f'rules for achievements not in the set: {", ".join(strange)}')
    missing = [a['id'] for a in items if 'pending' in rules.get(str(a['id']), {'pending': ''})]
    if missing:
        raise Problem(f'{len(missing)} of {len(items)} achievements without a decision: {missing}')
    kept, left = [], []
    known = official_reads() if SECTIONS.get(ident) == 'triggers' else set()
    for a in items:
        rule, where = rules[str(a['id'])], f'rule {a["id"]}'
        if 'left_out' in rule:
            if set(rule) != {'left_out'} or not str(rule['left_out']).strip():
                raise Problem(f'{where}: left_out needs its reason, and nothing else')
            left.append((a, str(rule['left_out']).strip()))
        elif SECTIONS.get(ident) == 'triggers':
            need = reads(a['definition'])
            if rule.get('trigger') == 'same-memory':
                if not a['definition'] or need is None or need - known:
                    extra = 'something not understood' if need is None else ', '.join(
                        sorted({f'0x{x:x}' + (' (pointer)' if c else '') for c, x in need - known})[:8])
                    raise Problem(f'{where}: it reads memory set 768 does not: {extra}')
            elif rule.get('trigger') != 'verified' or not str(rule.get('how', '')).strip():
                raise Problem(f'{where}: {rule}')
            kept.append((a, '{ KH_RULE_NONE, 0, 0, -1, 0, 0 }'))
        else:
            if 'rule' not in rule:
                raise Problem(f'{where}: {rule}')
            kept.append((a, c_rule(rule, where)))
    if len(kept) > MAX:
        raise Problem(f'{len(kept)} achievements; the menu holds {MAX}')
    return kept, left


# ---- writing --------------------------------------------------------------------------------------------------------
def c_string(value):
    return '"' + value.replace('\\', '\\\\').replace('"', '\\"').replace('\n', ' ').replace('??', '?\\?') + '"'


def comment(value):
    return value.replace('*/', '* /').replace('/*', '/ *').replace('\n', ' ')


def render(ident, kept, left, authors, i18n):
    lines = [f'/* RetroAchievements set {ident} (retroachievements.org/game/{ident}), credited to its authors:',
             f' * {comment(authors)}.',
             ' * Titles, descriptions, points and badge names are theirs. Local list: nothing is sent to RetroAchievements.',
             ' * Written by port/tools/gen_ra_section.py; do not hand edit. */',
             f'#define KH_RA_{ident}_COUNT {len(kept)}', f'#define KH_RA_{ident}_AUTHORS {c_string(authors)}']
    if left:
        lines += ['/* Left out, because this game cannot meet them:'] + \
                 [f' * {a["id"]} {comment(a["title"])}: {comment(why)}' for a, why in left] + [' */']
    triggers = SECTIONS.get(ident) == 'triggers'
    lines.append(f'static const KhOfficialAchievement gKhRa{ident}Set[] = {{')
    for a, _ in kept:
        texts = ['{ ' + c_string(a['title']) + ', ' + c_string(a['description']) + ' }']
        for lang in LANGS:
            pair = i18n.get(str(a['id']), {}).get(lang)
            texts.append('{ ' + c_string(pair[0]) + ', ' + c_string(pair[1]) + ' }' if pair else '{ 0, 0 }')
        lines.append(f'    {{ {a["id"]}u, {a["points"]}u, {c_string(a["badge"])}, '
                     f'{c_string(a["definition"] if triggers else "")}, {{ {", ".join(texts)} }} }},')
    if not kept:
        lines.append('    { 0 }')
    lines += ['};', f'static const KhRaRule gKhRa{ident}Rules[] = {{']
    lines += [f'    {rule}, /* {a["id"]} {comment(a["title"])} */' for a, rule in kept] or ['    { 0 }']
    return '\n'.join(lines + ['};']) + '\n'


def strip_of(kept, badges):
    """The list's own atlas: 64x64 badges, 10 per row."""
    from PIL import Image
    strip = Image.new('RGBA', (640, 64 * ((len(kept) + 9) // 10)), (0, 0, 0, 0))
    for i, (a, _) in enumerate(kept):
        path = badges / f'{a["badge"]}.png'
        if not path.is_file():
            raise Problem(f'badge missing: {path}')
        with Image.open(path) as image:
            if image.size != (64, 64):
                raise Problem(f'{path}: {image.size}, expected 64x64')
            strip.paste(image.convert('RGBA'), ((i % 10) * 64, (i // 10) * 64))
    return strip


def build_atlas(root):
    """Rows 0-9 of badges.png as they are, then each list's badges; cells.inc says where each begins."""
    from PIL import Image
    atlas_path = root / 'port/assets/achievements/badges.png'
    sets = root / 'port/achievements/ra_sets'
    with Image.open(atlas_path) as image:
        base = image.convert('RGBA')
    if base.width != 640 or base.height < FIRST_ROW * 64:
        raise Problem(f'{atlas_path}: rows 0-{FIRST_ROW - 1} expected; run gen_recom_badges.py first')
    base = base.crop((0, 0, 640, FIRST_ROW * 64))
    row, strips = FIRST_ROW, []
    lines = ['/* Each section\'s first cell in port/assets/achievements/badges.png (10 per row; rows 0-9 are the official set and',
             ' * the Re:CoM mode\'s own). Written by port/tools/gen_ra_section.py; do not hand edit. */']
    for ident in SECTIONS:
        lines.append(f'#define KH_RA_{ident}_CELL {row * 10}')
        path = sets / f'badges_{ident}.png'
        if path.is_file():
            with Image.open(path) as image:
                strips.append((row, image.convert('RGBA')))
            row += strips[-1][1].height // 64
    out = Image.new('RGBA', (640, row * 64), (0, 0, 0, 0))
    out.paste(base, (0, 0))
    for at, strip in strips:
        out.paste(strip, (0, at * 64))
    out.save(atlas_path, optimize=True)
    (sets / 'cells.inc').write_text('\n'.join(lines) + '\n', encoding='utf-8', newline='\n')
    return row


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('id', type=int, nargs='?')
    parser.add_argument('--set', type=Path, help='folder with logros.json and badges/')
    parser.add_argument('--authors', default='', help="the set's authors, as RetroAchievements credits them")
    parser.add_argument('--rules', type=Path)
    parser.add_argument('--template', action='store_true')
    parser.add_argument('--check', action='store_true')
    parser.add_argument('--atlas', action='store_true')
    parser.add_argument('--root', type=Path, default=ROOT, help='another tree to write in (tests)')
    args = parser.parse_args(argv)
    if args.atlas and args.id is None:
        print(f'atlas: {build_atlas(args.root)} rows; now python port/tools/gen_badges_inc.py')
        return 0
    if args.id is None or args.set is None:
        parser.error('an id and --set')
    if args.id not in SECTIONS and not (args.check or args.template):
        raise Problem(f'{args.id} is not one of the sections of ra_sections.h')
    items = read_set(args.set, args.id)
    rules_path = args.rules or args.root / f'port/achievements/ra_rules/{args.id}.json'
    print(f'set {args.id}: {len(items)} official achievements, {sum(a["points"] for a in items)} points')
    if args.template:
        if rules_path.exists():
            raise Problem(f'{rules_path} is there already')
        rules = {str(a['id']): {'pending': f'{a["title"]} | {a["description"]}'} for a in items}
        if SECTIONS.get(args.id) == 'triggers':
            known, level = official_reads(), 0x422c8  # gGameState.progression.level (EU 0x0203A2C8)
            same = 0
            for a in items:
                need = reads(a['definition'])
                if a['definition'] and need is not None and not need - known:
                    rules[str(a['id'])] = {'trigger': 'same-memory'}
                    same += 1
            print(f'{same} read only memory set 768 reads; '
                  f'{sum(((), level) in (reads(a["definition"]) or set()) for a in items)} read the level (0x{level:x})')
        rules_path.parent.mkdir(parents=True, exist_ok=True)
        rules_path.write_text(json.dumps(rules, ensure_ascii=False, indent=1) + '\n', encoding='utf-8', newline='\n')
        print(f'{rules_path}: decide each one')
        return 0
    if not rules_path.is_file():
        raise Problem(f'{rules_path} is missing: --template writes it')
    kept, left = sort_out(args.id, items, json.loads(rules_path.read_text(encoding='utf-8')))
    strip = strip_of(kept, args.set / 'badges')
    i18n_path = rules_path.with_suffix('.i18n.json')
    i18n = json.loads(i18n_path.read_text(encoding='utf-8')) if i18n_path.is_file() else {}
    print(f'{len(kept)} in, {len(left)} left out; without Spanish: {sum("es" not in i18n.get(str(a["id"]), {}) for a, _ in kept)}')
    for a, why in left:
        print(f'  left out {a["id"]} {a["title"]}: {why}')
    if args.check:
        return 0
    if not args.authors.strip():
        raise Problem("--authors: the set's authors must be credited (logros.json does not name them)")
    sets = args.root / 'port/achievements/ra_sets'
    (sets / f'set_{args.id}.inc').write_text(render(args.id, kept, left, args.authors.strip(), i18n),
                                             encoding='utf-8', newline='\n')
    if kept:
        strip.save(sets / f'badges_{args.id}.png', optimize=True)
    else:
        (sets / f'badges_{args.id}.png').unlink(missing_ok=True)
    print(f'atlas: {build_atlas(args.root)} rows; now python port/tools/gen_badges_inc.py')
    return 0


if __name__ == '__main__':
    sys.exit(main())
