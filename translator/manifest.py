"""函数替换清单：这些原函数不转译，直接换成宿主实现。
空当接龙没有静态链接的 CRT 数学函数、memcpy、setjmp（它用的是 msvcrt.dll 的导入），所以清单是空的。
保留这个模块是因为 sltrans.py 的接口需要它；格式说明见 slweb 的同名文件。"""
MATH = {}
RAW = {}
SETJMP = set()


def lookup(addr):
    return None
