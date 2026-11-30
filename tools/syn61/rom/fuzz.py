"""fuzz.py <out> <lines> [seed]: GBK text, read out of $EVV_ETI61/chsrom.dll, for diffing ours against chsrom.dll.

Lines are made of the dictionary's own words (so segmentation and the rules
are reached), the special words' keys, GB2312 symbols, digits, Latin and
annotations, in random runs."""
import os
import random
import struct
import sys

W = open(os.path.join(os.environ.get('EVV_ETI61', '.'), 'chsrom.dll'), 'rb').read()
at = lambda va: va - 0x10000000
out, n = sys.argv[1], int(sys.argv[2])
random.seed(int(sys.argv[3]) if len(sys.argv) > 3 else 1)

# hanzi: GB2312 rows b0-f7
hanzi = [bytes([a, b]) for a in range(0xb0, 0xf8) for b in range(0xa1, 0xff)
         if not (a == 0xd7 and b > 0xf9)]
# homophone words: entries of 2n bytes of key then codes
words = []
counts = struct.unpack_from('<7I', W, 0xc3398)
sizes = struct.unpack_from('<7I', W, 0xc33b4)
o = at(0x10034a3c)
for k in range(7):
    nch = k + 2
    for i in range(counts[k]):
        words.append(W[o + i * sizes[k]: o + i * sizes[k] + 2 * nch])
    o += counts[k] * sizes[k]
# special words' keys
for wva, width, key in ((0x100418d0, 4, 2), (0x100425b4, 6, 4), (0x10043a24, 8, 6),
                        (0x10043ba8, 4, 2), (0x10043e50, 6, 4), (0x1004426c, 15, 12),
                        (0x100417b8, 4, 2), (0x100417f8, 6, 4), (0x1004160c, 4, 2),
                        (0x10041660, 3, 2), (0x10041784, 6, 6)):
    nw = struct.unpack_from('<H', W, at(wva) - 8)[0]
    for i in range(nw):
        k = W[at(wva) + i * width: at(wva) + i * width + key].rstrip(b'\0')
        if len(k) % 2 == 0 and k:
            words.extend([k] * 3)
symb = [W[at(0x100408d8) + 17 * i: at(0x100408d8) + 17 * i + 2] for i in range(186)]
# a money sign whose number makes up the whole sentence crashes chsrom.dll
# in annotated mode (crashers): kept out unless asked for
if len(sys.argv) <= 4:
    symb = [s for i, s in enumerate(symb) if W[at(0x100408d8) + 17 * i + 2] != 0x4d]
common = [c.encode('gbk') for c in '的一是不了人我在有他这中大来上国个到说们为子和你地出道也时年得就那要下以生会自着去之过家学对可她里后小么心多天而能好都然没日于起还发成事只作当想看文无开手十用主行方又如前所本见经头面公同三已老从动两长知民样现分将外但身些与高意进把法此实回二理美点月明其种声全工己话儿者向情部正名定女问力机给等几很业最间新什打便位因重被走电四第门相次东政海口使教西再平真听世气信北少关并内加化由却代军产入先山五太水万市眼体别处总才场师书比住员九笑性通目华报立马命张活难神数件安表原车白应路期叫死常提感金何更反合放做系计或司利受光王果亲界及今京务制解各任至清物台象记边共风战干接它许八特觉望直服毛林题建南度统色字请交爱让认算论百吃义科怎元社术结六功指思非流每青管夫连远资队跟带花快条院变联言权往展该领传近留红治决周保达办运武半候七必城父强步完革深区即求品士转量空甚众技轻程告江语英基派满式李息写呢识极令黄德收脸钱党倒未持取设始版双历越史商千片容研像找友孩站广改议形委早房音火际则首单据导影失拿网香似斯专石若兵弟谁校读志飞观争究包组造落视济喜离虽坐集编宝谈府拉黑且随格尽剑讲布杀微怕母调局根曾准团段终乐切级克精哪官示冷域读']
latin = [b'Windows', b'IBM', b'OK', b'A', b'TV', b'abc', b'Beijing', b'ni3hao3',
         b'ma1', b'x', b'CEO', b'B2B', b'iPhone']
nums = [b'1949', b'10', b'1', b'3.14', b'50%', b'-5', b'+8', b'2008', b'12:30',
        b'3x4', b'100', b'0', b'7', b'777', b'99', b'2,000', b'1/2', b'1-2'] + ([b'$5'] if len(sys.argv) > 4 else [])
chnum = ['一二三', '十', '二十', '一百', '三点五', '第一', '五月', '十二日',
         '一九九八年', '波音747', '视窗98', '１２３', '３．５']
chnum = [s.encode('gbk') for s in chnum]
punct = ['，', '。', '？', '！', '、', '；', '：', '“', '”', '（', '）', '《', '》',
         '…', '—', '·']
punct = [s.encode('gbk') for s in punct]
ascp = [b',', b'.', b'?', b'!', b';', b':', b'"', b"'", b'(', b')', b'-', b'/',
        b'&', b'@', b'=', b'\\', b'|', b'^', b'_', b'#', b'*', b'~', b'<', b'>']
ann = [b' `gD ', b' `p10 ', b'`ga_', b' `ui ', b'`', b' `v1 ']

def piece():
    r = random.random()
    if r < 0.45:
        return random.choice(words)
    if r < 0.6:
        return random.choice(common) + (random.choice(common) if random.random() < .5 else b'')
    if r < 0.66:
        return random.choice(symb)
    if r < 0.72:
        return random.choice(nums)
    if r < 0.77:
        return random.choice(chnum)
    if r < 0.82:
        return random.choice(latin)
    if r < 0.9:
        return random.choice(punct)
    if r < 0.95:
        return random.choice(ascp)
    if r < 0.98:
        return b' ' * random.randint(1, 3)
    return random.choice(ann)

with open(out, 'wb') as f:
    for _ in range(n):
        k = random.randint(1, 25)
        line = b''.join(piece() for _ in range(k))
        line = line.replace(b'\n', b' ').replace(b'\r', b' ')
        if line.startswith(b'@'):
            line = b' ' + line
        if os.environ.get('FUZZ_CTL'):
            # index marks and parameters between texts, and now and then
            # addText's flag or processSentence's annotated flag changed,
            # or a processSentence with no text
            for _ in range(random.randint(0, 3)):
                r = random.random()
                if r < 0.4:
                    f.write(b'@I\n')
                elif r < 0.7:
                    f.write(b'@P' + random.choice([b'`v1', b'`ts1', b'`gD', b'`p10', b'`ui', b'x', b'`vb50']) + b'\n')
                elif r < 0.8:
                    f.write(b'@F%d\n' % random.choice([0, 1, 2]))
                elif r < 0.9:
                    f.write(b'@A%d\n' % random.choice([0, 1]))
                else:
                    f.write(b'@S\n')
            if random.random() < 0.3:
                # a text cut where a sentence or a word may not end
                line = line[:random.randint(1, len(line))]
        f.write(line + b'\n')
