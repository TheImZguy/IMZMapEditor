# IMZ Map Editor - builds data/props.txt from an OpenRage archetype catalogue (arch.tsv) and its name vocabulary.
# usage: python -I make_catalog.py arch.tsv vocabulary.txt out.txt
import sys, re, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mm import h64, joaat
arch_path, vocab_path, out_path = sys.argv[1:4]
arch = {}
for i, line in enumerate(open(arch_path, encoding='utf-8')):
    if i == 0: continue
    p = line.rstrip('\n').split('\t')
    arch.setdefault(int(p[1], 16), p)
j32 = {}
for k, p in arch.items(): j32.setdefault(int(p[0], 16), []).append(k)
skip = re.compile(r'(^|_)(s?lod|batch|batchlod|batchslod|proxy|occl|shadow|dummy|imposter)(_|$|\d)')
props = {}
for w in open(vocab_path, encoding='utf-8', errors='replace'):
    w = w.strip().lower()
    if not (w.startswith('prop_') or w.startswith('veg_')) or skip.search(w): continue
    if joaat(w) in j32:
        k = h64(w)
        if k in arch and arch[k][3] in ('ASSET_TYPE_DRAWABLE', 'ASSET_TYPE_FRAGMENT', 'ASSET_TYPE_DRAWABLEDICTIONARY') and arch[k][2] != 'CMloArchetypeDef': props[w] = arch[k]
CATS = [
    ('Ramps & Stunts', 'ramp stunt racing jump loop tube kicker wedge halfpipe'),
    ('Trees & Plants', 'veg tree bush palm hedge plant grass fern ivy flower pine oak maple mangrove cypress baldcypress sabal areca kudzu topiary crop coconut shrub cactus leaf leaves vine planter'),
    ('Money, Drugs & Weapons', 'cash money drugs weed coke cocaine meth gun ammo weapon rifle pistol jewel gold silver bronze safe vault'),
    ('Barriers & Traffic', 'barrier cone bollard traffic road parking jersey roadwork barricade'),
    ('Signs & Flags', 'sign flag flagpole billboard banner poster aframe marker'),
    ('Fences, Walls & Gates', 'fence fencetech wall gate chainlink rail railing'),
    ('Doors & Windows', 'door window hinge shutter garage'),
    ('Lights', 'light lights lamp streetlight walllight sconce pendant candle neon ceilinglight spotlight'),
    ('Furniture', 'table chair sofa bed desk cabinet shelf stool bench counter lounger couch dresser wardrobe dining armchair'),
    ('Electronics', 'tv phone computer laptop cctv camera atm antenna speaker monitor arcade aircon fan electricbox security'),
    ('Food & Drink', 'food drink drinkable bottle beer can soda coffee cup wine snack fruit produce grocery eat menu plate bowl jar tray'),
    ('Containers & Junk', 'box boxes crate container bin dumpster rub rubbish trash litter debris pallet barrel bag bagged scrap pile cardboard clutter tyre'),
    ('Construction & Industrial', 'excon construction crane tool pipe scaffold generator utilitypole wire tank vent metal industrial comind conv'),
    ('Water, Beach & Boats', 'beach boat dock ocean water coral parasol surf buoy shade pool'),
    ('Sports & Leisure', 'ball sport gym weight trophy toy swing target golf bowling skate club'),
]
cats = [(n, set(ws.split())) for n, ws in CATS]
out = ['# IMZ Map Editor prop catalogue: category|model name|size x,y,z (m)|box min x,y,z|box max x,y,z',
       '# Built from the game files (tools/make_catalog.py): %d props.' % len(props)]
counts = {}
for w in sorted(props):
    p = props[w]
    words = set(w.split('_'))
    cat = 'Everything Else'
    for n, s in cats:
        if words & s: cat = n; break
    mn = [float(x) for x in p[6].split(',')]; mx = [float(x) for x in p[7].split(',')]
    size = ','.join('%.2f' % (b - a) for a, b in zip(mn, mx))
    out.append('%s|%s|%s|%s|%s' % (cat, w, size, ','.join('%.2f' % x for x in mn), ','.join('%.2f' % x for x in mx)))
    counts[cat] = counts.get(cat, 0) + 1
open(out_path, 'w', encoding='utf-8', newline='\n').write('\n'.join(out) + '\n')
print(len(props), sorted(counts.items(), key=lambda x: -x[1]))
