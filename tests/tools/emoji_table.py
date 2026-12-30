#!/usr/bin/env python3
"""Turns Unicode's emoji list and CLDR's English keywords into our own compact table.

    U=$(nix build --no-link --print-out-paths nixpkgs#unicode-emoji)
    C=$(nix build --no-link --print-out-paths nixpkgs#cldr-annotations)
    python3 tests/tools/emoji_table.py $(find $U -name emoji-test.txt) \
        $(find $C -path '*/annotations/en.xml') $(find $C -path '*/annotationsDerived/en.xml') > src/app/emoji_table.c
    python3 tests/tools/emoji_table.py --names emoji_ka src/app/emoji_table.c \
        $(find $C -path '*/annotations/ka.xml') $(find $C -path '*/annotationsDerived/ka.xml') > src/app/emoji_ka.c

The second makes the names and words in another language, line for line beside the first.
One line for each emoji: the emoji, how it takes a skin tone (0 not at all, 1 after
the first character, 2 after every person), its name, more words to find it by.
"""
import re
import sys

NEWEST = 16.0  # what fonts in the field can draw
TONES = range(0x1F3FB, 0x1F400)
# Short names people know from chat programs, first in the list of words
KNOWN = {
    '😄': 'smile', '😃': 'smiley', '😁': 'grin', '😆': 'laughing', '😂': 'joy', '🤣': 'rofl', '😊': 'blush', '😉': 'wink', '😍': 'heart_eyes',
    '😘': 'kiss', '😎': 'cool sunglasses', '🤔': 'thinking', '😅': 'sweat_smile', '😢': 'cry', '😭': 'sob', '😡': 'rage', '😱': 'scream',
    '🙄': 'eye_roll', '😴': 'sleep', '🤷': 'shrug', '🤦': 'facepalm', '👍': '+1 thumbsup', '👎': '-1 thumbsdown', '👌': 'ok', '👏': 'clap',
    '🙏': 'pray thanks please', '🙌': 'raised_hands', '👋': 'wave hello bye', '💪': 'muscle', '❤️': 'heart love', '💔': 'broken_heart', '🔥': 'fire',
    '🎉': 'tada party', '✨': 'sparkles', '🚀': 'rocket', '✅': 'check done', '❌': 'x no', '⚠️': 'warning', '💯': '100', '👀': 'eyes', '☕': 'coffee',
    '🍷': 'wine', '🎂': 'birthday cake', '📎': 'paperclip attachment', '✉️': 'email letter', '📮': 'postbox', '📅': 'date', '🙂': 'slight_smile',
}


# In Georgian CLDR calls the organ simply a heart, and the heart a red one: what is looked for first comes first
KNOWN_KA = {'❤️': 'გული სიყვარული', '👍': 'კარგი კი', '👎': 'ცუდი არა', '🙏': 'გთხოვ მადლობა', '😂': 'სიცილი', '😊': 'ღიმილი', '🎉': 'ზეიმი გილოცავ', '🎂': 'დაბადება ტორტი',
            '👋': 'გამარჯობა ნახვამდის', '✅': 'შესრულებული', '⚠️': 'ყურადღება', '✉️': 'წერილი ფოსტა', '📎': 'დანართი', '📅': 'თარიღი', '🍷': 'ღვინო'}
NAMES_KA = {'🫀': 'გული, ორგანო'}


def tone1(cps, t):
    rest = cps[1:]
    if rest and rest[0] == 0xFE0F:
        rest = rest[1:]
    return [cps[0], t] + rest


def tone2(cps, t):
    out = []
    for c in cps:
        out.append(c)
        if c in (0x1F468, 0x1F469, 0x1F9D1):
            out.append(t)
    return out


def annotations(paths):
    names, words = {}, {}
    for path in paths:
        for cp, attr, text in re.findall(r'<annotation cp="([^"]+)"([^>]*)>([^<]*)</annotation>', open(path, encoding='utf-8').read()):
            text, cp = text.replace('&amp;', '&'), cp.replace('\ufe0f', '')
            if 'tts' in attr:
                names[cp] = text.strip()
            else:
                words[cp] = [w.strip() for w in text.split('|')]
    return names, words


def other_names(symbol, table, paths):
    names, words = annotations(paths)
    print('// Names and words of the emoji in another language: made by tests/tools/emoji_table.py from CLDR\'s lists.')
    print('// A line for each one in emoji_table.c, in its order: the name, tab, more words. Empty: only the English ones.')
    print(f'extern const char {symbol}[];')
    print(f'const char {symbol}[] =')
    n = known = 0
    for line in open(table, encoding='utf-8'):
        m = re.match(r'    "([^=\\][^\\]*)\\t\d', line)
        if not m:
            continue
        s = m[1].replace('\ufe0f', '')
        name = NAMES_KA.get(s) or names.get(s, '')
        more = KNOWN_KA.get(m[1], '').split()
        have = set(re.split(r'\W+', name)) | set(more)
        for w in words.get(s, []):
            if not set(re.split(r'\W+', w)) <= have:
                more.append(w)
                have |= set(re.split(r'\W+', w))
        text = f'{name}\\t{" ".join(more)}\\n'.replace('"', '\\"')
        print(f'    "{text}"')
        n += 1
        known += bool(name)
    print('    ;')
    print(n, 'emoji,', known, 'with a name', file=sys.stderr)


def main():
    if sys.argv[1] == '--names':
        return other_names(sys.argv[2], sys.argv[3], sys.argv[4:])
    words = {}
    for path in sys.argv[2:]:
        for cp, attr, text in re.findall(r'<annotation cp="([^"]+)"([^>]*)>([^<]*)</annotation>', open(path, encoding='utf-8').read()):
            if 'tts' not in attr:
                words[cp.replace('️', '')] = [w.strip() for w in text.replace('&amp;', '&').split('|')]
    groups, every = [], set()
    for line in open(sys.argv[1], encoding='utf-8'):
        if line.startswith('# group: '):
            groups.append((line[9:].strip(), []))
        m = re.match(r'([0-9A-F ]+?)\s*; fully-qualified\s*# \S+ E([\d.]+) (.*)', line)
        if not m or float(m[2]) > NEWEST:
            continue
        cps = [int(c, 16) for c in m[1].split()]
        every.add(tuple(cps))
        if not any(c in TONES for c in cps):
            groups[-1][1].append((cps, m[3].strip()))
    print('// The emoji, with their names: made by tests/tools/emoji_table.py from Unicode\'s and CLDR\'s lists.')
    print('// Each line: emoji, tab, 0 to 2 (how it takes a skin tone), its name, tab, more words. "=" begins a group.')
    print('extern const char emoji_table[];')
    print('const char emoji_table[] =')
    n = 0
    for name, items in groups:
        if not items:
            continue
        print(f'    "={name}\\n"')
        for cps, label in items:
            s = ''.join(map(chr, cps))
            kind = 0
            for k, fn in ((1, tone1), (2, tone2)):
                if all(fn(cps, t) != cps and tuple(fn(cps, t)) in every for t in TONES):
                    kind = k
                    break
            have = set(re.split(r'\W+', label.lower()))
            more = KNOWN.get(s, '').split()
            for w in words.get(s.replace('️', ''), []):
                if not set(re.split(r'\W+', w.lower())) <= have and w not in more:
                    more.append(w)
                    have |= set(re.split(r'\W+', w.lower()))
            line = f'{s}\\t{kind}{label}\\t{" ".join(more)}\\n'.replace('"', '\\"')
            print(f'    "{line}"')
            n += 1
    print('    ;')
    print(n, 'emoji', file=sys.stderr)


main()
