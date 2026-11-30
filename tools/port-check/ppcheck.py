#!/usr/bin/env python3
"""合并后结构自检：C/C++ 括号在「每个预处理分支内部」是否自洽。

用途：手工解冲突 / 跨平台 #if 分支最常见的隐蔽错误是
「分支 A 多开一个 { 、分支 B 补上」——编辑器里看着对，但任何一个单一配置
（PL_BUILD_YDP02X 或 PL_BUILD_YDP03X）编译都会报错。

用法:
    python3 tools/port-check/ppcheck.py [路径...]     # 默认检查 src/
退出码: 0 全通过 / 1 有问题
"""
import io
import os
import re
import sys

PP = re.compile(r"^\s*#\s*(if|ifdef|ifndef|elif|else|endif)\b")


def strip_code(src: str) -> str:
    """去掉注释/字符串/字符字面量/raw string，只留结构符号。"""
    out = []
    i, n = 0, len(src)
    while i < n:
        c = src[i]
        if c == "/" and i + 1 < n and src[i + 1] == "/":
            while i < n and src[i] != "\n":
                i += 1
        elif c == "/" and i + 1 < n and src[i + 1] == "*":
            i += 2
            while i + 1 < n and not (src[i] == "*" and src[i + 1] == "/"):
                i += 1
            i += 2
        elif c == "R" and i + 1 < n and src[i + 1] == '"':
            j = i + 2
            paren = src.find("(", j)
            if paren < 0:
                i += 1
                continue
            delim = src[j:paren]
            end = src.find(")" + delim + '"', paren)
            i = (end + len(delim) + 2) if end >= 0 else n
        elif c in "\"'":
            q = c
            i += 1
            while i < n:
                if src[i] == "\\":
                    i += 2
                    continue
                if src[i] == q:
                    i += 1
                    break
                i += 1
        else:
            out.append(c)
            i += 1
    return "".join(out)


def check_file(path):
    """返回 [(行号, 描述)]，空列表表示通过。"""
    problems = []
    lines = io.open(path, encoding="utf-8", errors="replace").read().splitlines(True)
    stack = []  # [{'at': 行号, 'deltas': [...], 'cur': 本分支括号增量}]
    for ln, raw in enumerate(lines, 1):
        code = strip_code(raw)
        m = PP.match(code)
        if m:
            kw = m.group(1)
            if kw in ("if", "ifdef", "ifndef"):
                stack.append({"at": ln, "deltas": [], "cur": 0})
            elif kw in ("elif", "else"):
                if stack:
                    stack[-1]["deltas"].append(stack[-1]["cur"])
                    stack[-1]["cur"] = 0
            elif kw == "endif":
                if stack:
                    e = stack.pop()
                    e["deltas"].append(e["cur"])
                    if len(set(e["deltas"])) > 1:
                        problems.append((e["at"],
                                         "#if 的各分支括号增量不一致 %s" % e["deltas"]))
        else:
            if stack:
                stack[-1]["cur"] += code.count("{") - code.count("}")
    for e in stack:
        problems.append((e["at"], "#if 未闭合"))
    return problems


def main():
    roots = sys.argv[1:] or ["src"]
    files = []
    for root in roots:
        if os.path.isfile(root):
            files.append(root)
            continue
        for dirpath, dirnames, filenames in os.walk(root):
            dirnames[:] = [d for d in dirnames if d not in (".git", "external", "build")]
            for fn in filenames:
                if fn.endswith((".cpp", ".cc", ".h", ".hpp")):
                    files.append(os.path.join(dirpath, fn))

    bad = 0
    for f in sorted(files):
        for ln, why in check_file(f):
            bad += 1
            print("!! %s:%d  %s" % (f, ln, why))
    print("检查 %d 个文件，问题 %d 个" % (len(files), bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
