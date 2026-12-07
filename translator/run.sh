#!/bin/sh
# 用大线程栈运行 sltrans（被调函数签名是递归求的，默认栈不够）。参数原样传给 sltrans.py。
T=$(cd "$(dirname "$0")" && pwd)
exec "$T/../.venv/bin/python" -c "
import sys, threading
sys.path.insert(0, '$T'); sys.argv = ['sltrans'] + sys.argv[1:]
import sltrans
threading.stack_size(256 * 1024 * 1024); t = threading.Thread(target=sltrans.main); t.start(); t.join()" "$@" 2>&1 | grep -v RuntimeWarning
