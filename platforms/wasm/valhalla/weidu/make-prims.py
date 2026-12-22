#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""The C side of a bytecode program, from `ocamlc -output-obj`'s C file.

    python3 -I make-prims.py PROGRAM.c RUNTIME_DIR OUT_DIR C_SOURCES...

OUT_DIR/prims.c: the table of C primitives with the prototypes the sources give them (WebAssembly traps on a call
through a pointer of another type), checked against the number of arguments the bytecode calls each with, and stubs
that fail loudly for those the sandbox has no use for (sockets, processes).
OUT_DIR/code.c: the program itself.
"""

import re
import sys

bc, runtime, outDir, srcs = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4:]
t = open(bc).read()
prims = re.findall(r"\bcaml_builtin_cprim\[\] = \{(.*?)\}", t, re.S)[0]
prims = [re.sub(r"^\(c_primitive\)", "", p.strip()) for p in prims.split(",") if p.strip() and p.strip() != "0"]
protos = {}
for f in srcs:
    s = re.sub(r"/\*.*?\*/", "", open(f, encoding="latin-1").read(), flags=re.S)
    for m in re.finditer(
        r"(?:CAMLprim|CAMLexport|^)\s*(?:CAMLprim\s+)?value\s+(?:CAMLalloc_point_here\s+)?(\w+)\s*\(([^;{)]*)\)\s*(\{|[a-zA-Z_ ;*,\n]*\{)?",
        s,
        re.M,
    ):
        n, a = m.group(1), m.group(2)
        a = " ".join(a.split())
        if n not in protos or m.group(3):
            protos[n] = a
    # comparison/arith macros of floats/ints are plain
for op in "add sub mul div mod and or xor".split():
    protos["caml_int64_" + op] = "value a, value b"
protos["caml_int64_neg"] = "value a"
for op in "eq ge gt le lt".split():
    protos["caml_%s_float" % op] = "value a, value b"


def norm(a):
    if a in ("", "void"):
        return "void"
    r = []
    for p in a.split(","):
        p = p.strip()
        if "*" in p or "argv" in p and p != "value argv":
            r.append("value *")
        elif p.startswith("int"):
            r.append("int")
        elif "long" in p:
            r.append(p.rsplit(" ", 1)[0])
        elif not p.startswith("value") and p != "...":
            r.append("value")
        else:
            r.append("value")
    return ", ".join(r)


# the number of arguments each primitive is called with, read from the bytecode itself
code = [int(x, 16) for x in re.findall(r"0x([0-9a-f]+)", t[t.index("caml_code[]") : t.index("};")])]
enum = open(runtime + "/caml/instruct.h").read().split("enum instructions {")[1].split("FIRST_UNIMPLEMENTED_OP")[0]
ops = re.findall(r"\w+", enum)
one = set(
    """
    PUSHACC ACC POP ASSIGN PUSHENVACC ENVACC PUSH_RETADDR APPLY APPTERM1 APPTERM2 APPTERM3 RETURN GRAB PUSHGETGLOBAL
    GETGLOBAL SETGLOBAL PUSHATOM ATOM MAKEBLOCK1 MAKEBLOCK2 MAKEBLOCK3 MAKEFLOATBLOCK GETFIELD GETFLOATFIELD
    SETFIELD SETFLOATFIELD BRANCH BRANCHIF BRANCHIFNOT PUSHTRAP C_CALL1 C_CALL2 C_CALL3 C_CALL4 C_CALL5 PUSHCONSTINT
    CONSTINT OFFSETINT OFFSETREF PUSHOFFSETCLOSURE OFFSETCLOSURE
    """.split()
)
two = set(
    """
    APPTERM CLOSURE PUSHGETGLOBALFIELD GETGLOBALFIELD MAKEBLOCK C_CALLN BEQ BNEQ BLTINT BLEINT BGTINT BGEINT BULTINT
    BUGEINT GETPUBMET
    """.split()
)
arity = {}
i = 0
while i < len(code):
    o, a = ops[code[i]], code[i + 1 : i + 3]
    if o.startswith("C_CALL"):
        p, k = (prims[a[1]], -1) if o == "C_CALLN" else (prims[a[0]], int(o[6]))
        if arity.setdefault(p, k) != k:
            sys.exit(f"{p}: called with {arity[p]} and {k} arguments")
    i += {"SWITCH": lambda: 2 + (a[0] & 0xFFFF) + (a[0] >> 16), "CLOSUREREC": lambda: 3 + a[0]}.get(
        o, lambda: 2 if o in one else 3 if o in two else 1
    )()
missing, wrapped = [], []
with open(outDir + "/prims.c", "w") as f:
    f.write('#include "stubs.h"\n')
    entry = []
    for p in prims:
        k = arity.get(p)
        types = ["value *", "int"] if k == -1 else ["value"] * (k or 1)
        have = norm(protos[p]).split(", ") if p in protos else None
        if k is None:
            entry.append("(c_primitive)unused")
            continue  # never called
        entry.append("(c_primitive)" + p)
        if have == types:
            f.write(f'extern value {p}({", ".join(types)});\n')
            continue
        entry[-1] = "(c_primitive)s_" + p
        params = ", ".join(f"{x} a{n}" for n, x in enumerate(types))
        if have and len(have) == len(types):  # pointers where the interpreter passes values
            wrapped.append(p)
            f.write(
                f'extern value {p}({", ".join(have)});\nstatic value s_{p}({params}) {{ return {p}({", ".join(f"({x}) a{n}" for n,x in enumerate(have))}); }}\n'
            )
        elif have:
            sys.exit(f"{p}: defined with ({have}), called with {types}")
        else:
            missing.append(p)
            f.write(f'static value s_{p}({params}) {{ missing("{p}"); }}\n')
    f.write(
        "typedef value (*c_primitive)(void);\nc_primitive caml_builtin_cprim[] = {\n"
        + ",\n".join(entry)
        + ",\n0};\nconst char * caml_names_of_builtin_cprim[] = {\n"
        + "".join(f'"{p}",\n' for p in prims)
        + "0};\n"
    )
print("not in the sandbox:", " ".join(missing))
print("wrapped:", " ".join(wrapped))
i = t.index("extern value ")
j = t.index("void caml_startup(char_os")
t = t[:i] + "typedef value (*c_primitive)(void);\n" + t[j:]
open(outDir + "/code.c", "w").write(t)
