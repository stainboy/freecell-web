#!/usr/bin/env python3
"""打两个发布包（放在 work/release/，不进 git）：
  freecell-static.zip        纯静态网站目录（解压后起任意静态服务器即可玩）
  freecell-xp-original.zip   原始的 空当接龙.exe 和 cards.dll（对照用），附来源与版权说明
用法：mkrelease.py（在仓库根目录、./build.sh 之后运行）"""
import hashlib, os, zipfile

SOURCE = 'https://dn710109.ca.archive.org/0/items/WXP_Games_Apps_All_Languages/Windows%20XP%20Files.zip'
os.makedirs('work/release', exist_ok=True)

with zipfile.ZipFile('work/release/freecell-static.zip', 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for name in sorted(os.listdir('freecell-static')):
        path = os.path.join('freecell-static', name)
        assert os.path.isfile(path) and not os.path.islink(path), path + ' 必须是普通文件'
        z.write(path, 'freecell-static/' + name)

exe = [n for n in os.listdir('orig') if n.endswith('.exe')][0]
files = [exe, 'cards.dll']
lines = ['Windows XP 简体中文版“空当接龙”的原始文件（对照 / 学习用）', '',
         '来源：' + SOURCE, '（压缩包内路径：Windows XP Files/Simplified Chinese/）', '',
         '版权属于 Microsoft Corporation。这些文件不在本项目的 MIT 许可范围内，仅为对照网页版的行为而附。', '', 'sha256：']
for n in files:
    lines.append('  %s  %s' % (hashlib.sha256(open(os.path.join('orig', n), 'rb').read()).hexdigest(), n))
lines += ['', '文件版本：freecell 5.1.2600.0 (xpclient.010817-1148)；cards.dll 同属 Windows XP (2600)。', '']
with zipfile.ZipFile('work/release/freecell-xp-original.zip', 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for n in files: z.write(os.path.join('orig', n), 'freecell-xp-original/' + n)
    z.writestr('freecell-xp-original/README.txt', '\r\n'.join(lines))
for n in sorted(os.listdir('work/release')): print(n, os.path.getsize(os.path.join('work/release', n)))
