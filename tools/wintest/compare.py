#!/usr/bin/env python3
"""逐像素比较两组画牌结果（真 Windows 的 vs. 转译版的）。 compare.py 参考目录 被测目录"""
import sys
W, H = 13 * 80, 5 * 104
bad = 0
for m in range(8):
    a = open('%s/mode%d.bgra' % (sys.argv[1], m), 'rb').read(); b = open('%s/mode%d.bgra' % (sys.argv[2], m), 'rb').read()
    diff = [i for i in range(W * H) if a[4 * i:4 * i + 3] != b[4 * i:4 * i + 3]]
    cells = sorted({(i // W // 104, i % W // 80) for i in diff})
    print('mode %d: %d / %d 像素不同%s' % (m, len(diff), W * H, ('；涉及的格子(行,列): %s' % cells[:20]) if diff else ''))
    bad += len(diff)
sys.exit(1 if bad else 0)
