#!/usr/bin/env python3
"""把真 Windows 上原版程序的采样（dealsample.ps1 的输出）和转译版、参考算法三方比较。
  dealcompare.py deals.txt 原生可执行文件 image.bin"""
import os, re, sys
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import dealcheck
bad = 0
for line in open(sys.argv[1], encoding='utf-8'):
    w = line.split()
    if line.startswith('deal'):
        shown = int(re.search(r'#(\d+)', line).group(1))               # 原版窗口标题里的局号
        nums = [int(x) for x in line[line.index(']') + 1:].split()]
        orig = [[nums[c * 21 + r] for r in range(21) if nums[c * 21 + r] != -1] for c in range(9)]
        ours = dealcheck.translated_deal(sys.argv[2], sys.argv[3], shown); ref = dealcheck.reference_deal(shown)
        ok = orig[0] == [] and orig[1:] == ours == ref; bad += not ok
        print('局 #%d：原版(真 Windows) / 转译版 / 参考算法 %s' % (shown, '三方一致' if ok else '不一致!'))
    elif line.startswith('rand'):
        seed = int(w[1]); state = seed; mine = []
        for _ in range(52): state = (state * 214013 + 2531011) & 0xffffffff; mine.append((state >> 16) & 0x7fff)
        ok = mine == [int(x) for x in w[2:]]; bad += not ok
        print('   msvcrt rand（种子 %d，前 52 个）：%s' % (seed, '与宿主实现一致' if ok else '不一致!'))
sys.exit(1 if bad else 0)
