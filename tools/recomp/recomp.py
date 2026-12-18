"""Static recompiler: MIPS R3000A (splat output) -> C.

Reads the functions splat wrote for each module (`glabel`/`endlabel` blocks; every
instruction line carries `/* offset vram raw */`), decodes the instructions
itself, and writes one C function per MIPS function against src/runtime/recomp.h.

Usage:
  python tools/recomp/recomp.py [-e ENTRIES_FILE] [-H HOOKS_FILE -k HOOK_IDS_H] [-n NAMESPACE]
                                OUT_DIR MODULE [MODULE ...]
  HOOKS_FILE: the disc's runtime hooks (see apply_hooks); HOOK_IDS_H: the runtime's
  src/runtime/hooks.h, which numbers every hook name the same for every disc.
  NAMESPACE goes in front of every C name (ac1_eu_main_80011000, ac1_eu_modules), so
  several discs' code fits in one program.
  ENTRIES_FILE lists extra entry points inside functions (one hex address per
  line, # comments), e.g. code that runs when setjmp "returns" a second time.
  MODULE = prefix:asm_dir[:resident]
    prefix   C name prefix, e.g. main or ov205
    asm_dir  splat asm folder, e.g. build/ac1-eu/split/main/asm
    resident the module is always loaded (the main exe), so other modules may
             call its functions directly; calls into non-resident modules
             (swappable overlays) are dispatched through recomp_call at run time.

Example:
  python tools/recomp/recomp.py src/recomp/generated/ac1-eu main:build/ac1-eu/split/main/asm:resident ov205:build/ac1-eu/split/engine205/asm
"""
from __future__ import annotations

import bisect
import os
import re
import sys
from dataclasses import dataclass, field

INSTR_RE = re.compile(r"/\*\s+[0-9A-F]+\s+([0-9A-F]{8})\s+([0-9A-F]{8})\s+\*/")
# splat writes a few called functions as data (dlabel func_...) when they contain odd words.
GLABEL_RE = re.compile(r"^\s*(?:glabel\s+(\S+)|dlabel\s+(func_\S+))")
ENDLABEL_RE = re.compile(r"^\s*end(?:d)?label\s+(\S+)")  # enddlabel: splat kept a forced function as data
ALABEL_RE = re.compile(r"^\s*alabel\s+(\S+)")
JLABEL_RE = re.compile(r"^\s*jlabel\s+\.L([0-9A-F]{8})")

DATA_WORD_RE = re.compile(r"/\*\s+[0-9A-F]+\s+([0-9A-F]{8})\s+([0-9A-F]{8})\s+\*/\s+\.word\b")

FUNCS_PER_FILE = 150


@dataclass
class Func:
    name: str           # splat name (func_XXXXXXXX)
    addr: int
    instrs: list = field(default_factory=list)   # [(vram, word)]
    jlabels: set = field(default_factory=set)    # jump table targets inside the function
    alts: list = field(default_factory=list)     # alternate entry addresses
    hook: tuple | None = None                    # (runtime hook id, arg, ind) called on entry
    hook_exit: bool = False                      # also call rc_hook_exit(id) when it returns

    @property
    def end(self) -> int:
        return self.instrs[-1][0] + 4 if self.instrs else self.addr


NAMESPACE = ""   # -n: put in front of every C name, so several discs fit in one program


@dataclass
class Module:
    prefix: str
    asm_dir: str
    resident: bool
    funcs: list = field(default_factory=list)
    pointers: list = field(default_factory=list)   # [(where, address)] for the same
    from_data: int = 0                             # entry points added for those
    data_words: set = field(default_factory=set)   # word-aligned RAM addresses found in its data

    @property
    def sym(self) -> str:
        """The module's C name (its file names stay `prefix`)."""
        return f"{NAMESPACE}_{self.prefix}" if NAMESPACE else self.prefix

    def cname(self, addr: int) -> str:
        return f"{self.sym}_{addr:08X}"


def parse_module(m: Module) -> None:
    files = []
    for root, _, names in os.walk(m.asm_dir):
        files += [os.path.join(root, n) for n in names if n.endswith(".s")]
    for path in sorted(files):
        cur = None
        for line in open(path, encoding="utf-8", errors="replace"):
            d = DATA_WORD_RE.search(line)
            if d:
                v = int.from_bytes(bytes.fromhex(d.group(2)), "little")
                if v >> 21 == 0x80000000 >> 21 and not v & 3:
                    m.data_words.add(v)
                    m.pointers.append((int(d.group(1), 16), v))
            g = GLABEL_RE.match(line)
            if g:
                cur = Func(g.group(1) or g.group(2), 0)
                continue
            if cur is None:
                continue
            if ENDLABEL_RE.match(line):
                if cur.instrs:
                    cur.addr = cur.instrs[0][0]
                    m.funcs.append(cur)
                cur = None
                continue
            j = JLABEL_RE.match(line)
            if j:
                cur.jlabels.add(int(j.group(1), 16))
                continue
            a = ALABEL_RE.match(line)
            if a:
                cur.alts.append(None)  # resolved to the next instruction's address
                continue
            mi = INSTR_RE.search(line)
            if mi:
                vram = int(mi.group(1), 16)
                word = int.from_bytes(bytes.fromhex(mi.group(2)), "little")
                if cur.alts and cur.alts[-1] is None:
                    cur.alts[-1] = vram
                cur.instrs.append((vram, word))
    m.funcs.sort(key=lambda f: f.addr)


# ---- decoding helpers -------------------------------------------------------

def s16(x: int) -> int:
    return x - 0x10000 if x & 0x8000 else x


def u32(x: int) -> str:
    return f"0x{x & 0xFFFFFFFF:X}u"


def fields(w: int):
    return (w >> 26, (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31, (w >> 6) & 31, w & 63)


BRANCH, JUMP, JAL, JR, JALR, SIMPLE = range(6)


def kind_of(w: int) -> int:
    op, rs, rt, rd, sa, fn = fields(w)
    if op == 0:
        if fn == 8:
            return JR
        if fn == 9:
            return JALR
        return SIMPLE
    if op == 1:
        return BRANCH
    if op == 2:
        return JUMP
    if op == 3:
        return JAL
    if op in (4, 5, 6, 7):
        return BRANCH
    return SIMPLE


def branch_target(pc: int, w: int) -> int:
    return (pc + 4 + (s16(w & 0xFFFF) << 2)) & 0xFFFFFFFF


def jump_target(pc: int, w: int) -> int:
    return ((pc + 4) & 0xF0000000) | ((w & 0x03FFFFFF) << 2)


class Stats:
    def __init__(self):
        self.funcs = self.instrs = self.dyn_calls = self.dyn_jumps = 0
        self.invalid = 0
        self.branch_in_delay = 0


def simple(pc: int, w: int, st: Stats) -> str:
    """C for a non-control-flow instruction ('' for nop)."""
    op, rs, rt, rd, sa, fn = fields(w)
    imm = w & 0xFFFF
    simm = s16(imm)
    R = lambda n: "0u" if n == 0 else f"r[{n}]"  # noqa: E731
    addr = f"{R(rs)} + {u32(simm)}" if simm else R(rs)

    def setr(n, expr):
        return "" if n == 0 else f"r[{n}] = {expr};"

    if w == 0:
        return ""
    if op == 0:
        if fn == 0: return setr(rd, f"{R(rt)} << {sa}")
        if fn == 2: return setr(rd, f"{R(rt)} >> {sa}")
        if fn == 3: return setr(rd, f"(uint32_t)((int32_t){R(rt)} >> {sa})")
        if fn == 4: return setr(rd, f"{R(rt)} << ({R(rs)} & 31)")
        if fn == 6: return setr(rd, f"{R(rt)} >> ({R(rs)} & 31)")
        if fn == 7: return setr(rd, f"(uint32_t)((int32_t){R(rt)} >> ({R(rs)} & 31))")
        if fn == 12: return f"recomp_syscall(c, {u32(pc)});"
        if fn == 13: return f"recomp_break(c, {u32(pc)}, {u32((w >> 6) & 0xFFFFF)});"
        if fn == 16: return setr(rd, "c->hi")
        if fn == 17: return f"c->hi = {R(rs)};"
        if fn == 18: return setr(rd, "c->lo")
        if fn == 19: return f"c->lo = {R(rs)};"
        if fn == 24:
            return (f"{{ int64_t p = (int64_t)(int32_t){R(rs)} * (int32_t){R(rt)}; "
                    f"c->lo = (uint32_t)p; c->hi = (uint32_t)((uint64_t)p >> 32); }}")
        if fn == 25:
            return (f"{{ uint64_t p = (uint64_t){R(rs)} * {R(rt)}; "
                    f"c->lo = (uint32_t)p; c->hi = (uint32_t)(p >> 32); }}")
        if fn == 26: return f"cpu_div(c, {R(rs)}, {R(rt)});"
        if fn == 27: return f"cpu_divu(c, {R(rs)}, {R(rt)});"
        if fn in (32, 33, 37) and rd and (rs == 0) != (rt == 0):   # a move: the tag goes along
            return f"r[{rd}] = r[{rs or rt}]; c->t[{rd}] = c->t[{rs or rt}];"
        if fn in (32, 33): return setr(rd, f"{R(rs)} + {R(rt)}")  # add: overflow trap ignored
        if fn in (34, 35): return setr(rd, f"{R(rs)} - {R(rt)}")
        if fn == 36: return setr(rd, f"{R(rs)} & {R(rt)}")
        if fn == 37: return setr(rd, f"{R(rs)} | {R(rt)}")
        if fn == 38: return setr(rd, f"{R(rs)} ^ {R(rt)}")
        if fn == 39: return setr(rd, f"~({R(rs)} | {R(rt)})")
        if fn == 42: return setr(rd, f"(int32_t){R(rs)} < (int32_t){R(rt)}")
        if fn == 43: return setr(rd, f"{R(rs)} < {R(rt)}")
    elif op in (8, 9): return setr(rt, f"{R(rs)} + {u32(simm)}")
    elif op == 10: return setr(rt, f"(int32_t){R(rs)} < {simm}")
    elif op == 11: return setr(rt, f"{R(rs)} < {u32(simm)}")
    elif op == 12: return setr(rt, f"{R(rs)} & 0x{imm:X}u")
    elif op == 13: return setr(rt, f"{R(rs)} | 0x{imm:X}u")
    elif op == 14: return setr(rt, f"{R(rs)} ^ 0x{imm:X}u")
    elif op == 15: return setr(rt, u32(imm << 16))
    elif op == 16:  # COP0
        if rs == 0: return setr(rt, f"c->cop0[{rd}]")
        if rs == 4: return f"cop0_mtc0(c, {rd}, {R(rt)});"
        if rs == 16 and fn == 16: return "cop0_rfe(c);"
    elif op == 18:  # COP2 (GTE)
        if w & (1 << 25): return f"gte_cmd(c, 0x{w & 0x1FFFFFF:X}u);"
        if rs == 0: return setr(rt, f"gte_mfc2(c, {rd})") + (f" c->t[{rt}] = gte_tag(c, {rd});" if rt and 12 <= rd <= 15 else "")
        if rs == 2: return setr(rt, f"gte_cfc2(c, {rd})")
        if rs == 4:
            if 12 <= rd <= 15: return f"gte_mtc2t(c, {rd}, {R(rt)}, c->t[{rt}]);"
            return f"gte_mtc2(c, {rd}, {R(rt)});"
        if rs == 6: return f"gte_ctc2(c, {rd}, {R(rt)});"
    elif op in (32, 33, 35, 36, 37):
        read = {32: "mem_r8", 33: "mem_r16", 35: "mem_r32", 36: "mem_r8", 37: "mem_r16"}[op]
        if rt == 0:
            return f"(void){read}({addr});"
        if op == 32: return f"r[{rt}] = (uint32_t)(int32_t)(int8_t)mem_r8({addr});"
        if op == 33: return f"r[{rt}] = (uint32_t)(int32_t)(int16_t)mem_r16({addr});"
        if op == 35: return f"{{ uint32_t a = {addr}; r[{rt}] = mem_r32(a); c->t[{rt}] = rc_tag(a); }}"
        return f"r[{rt}] = {read}({addr});"
    elif op in (34, 38):   # an aligned one moves the whole word
        name, whole = ("mem_lwl", 3) if op == 34 else ("mem_lwr", 0)
        return "" if rt == 0 else (f"{{ uint32_t a = {addr}; r[{rt}] = {name}(a, {R(rt)}); "
                                   f"if ((a & 3) == {whole}) c->t[{rt}] = rc_tag(a); }}")
    elif op == 40: return f"mem_w8({addr}, {R(rt)});"
    elif op == 41: return f"mem_w16({addr}, {R(rt)});"
    elif op in (42, 46):
        name, whole = ("mem_swl", 3) if op == 42 else ("mem_swr", 0)
        return f"{{ uint32_t a = {addr}; {name}(a, {R(rt)}); if ((a & 3) == {whole}) rc_tag_set(a, c->t[{rt}]); }}"
    elif op == 43:
        if rt == 0: return f"mem_w32({addr}, 0u);"
        return f"{{ uint32_t a = {addr}; mem_w32(a, r[{rt}]); rc_tag_set(a, c->t[{rt}]); }}"
    elif op == 50: return f"gte_lwc2(c, {rt}, {addr});"
    elif op == 58:
        if 12 <= rt <= 15: return f"{{ uint32_t a = {addr}; mem_w32(a, gte_mfc2(c, {rt})); rc_tag_set(a, gte_tag(c, {rt})); }}"
        return f"mem_w32({addr}, gte_mfc2(c, {rt}));"
    st.invalid += 1
    return f"recomp_invalid(c, {u32(pc)}, {u32(w)});"


def branch_cond(w: int) -> str:
    op, rs, rt, *_ = fields(w)
    R = lambda n: "0u" if n == 0 else f"r[{n}]"  # noqa: E731
    if op == 4: return f"{R(rs)} == {R(rt)}"
    if op == 5: return f"{R(rs)} != {R(rt)}"
    if op == 6: return f"(int32_t){R(rs)} <= 0"
    if op == 7: return f"(int32_t){R(rs)} > 0"
    # REGIMM: bit 0 of rt selects bgez/bltz, bits 4..1 == 1000 selects the linking forms
    return f"(int32_t){R(rs)} >= 0" if rt & 1 else f"(int32_t){R(rs)} < 0"


def regimm_links(w: int) -> bool:
    op, rs, rt, *_ = fields(w)
    return op == 1 and (rt & 0x1E) == 0x10


# ---- function generation ----------------------------------------------------

class Gen:
    def __init__(self, mod: Module, all_mods: list[Module]):
        self.mod = mod
        self.local = {f.addr: f for f in mod.funcs}
        for f in mod.funcs:
            for a in f.alts:
                if a is not None:
                    self.local.setdefault(a, f)
        self.resident = {}
        for m in all_mods:
            if m.resident and m is not mod:
                for f in m.funcs:
                    self.resident[f.addr] = m.cname(f.addr)
                    for a in f.alts:
                        if a is not None:
                            self.resident.setdefault(a, m.cname(a))
        self.externs: set[str] = set()
        self.st = Stats()

    def direct_name(self, target: int):
        if target in self.local:
            return self.mod.cname(target)
        if target in self.resident:
            self.externs.add(self.resident[target])
            return self.resident[target]
        return None

    def call(self, target: int) -> str:
        n = self.direct_name(target)
        if n:
            return f"{n}(c);"
        self.st.dyn_calls += 1
        return f"recomp_call(c, {u32(target)});"

    def tail(self, target: int) -> str:
        n = self.direct_name(target)
        if n:
            return f"{{ {n}(c); return; }}"
        self.st.dyn_jumps += 1
        return f"{{ recomp_jump(c, {u32(target)}); return; }}"

    def function(self, f: Func) -> str:
        """C for one MIPS function. With extra entry points, the body is shared:
        a static body function takes the entry address and jumps to its label,
        and each entry point is a one-line wrapper."""
        st = self.st
        addrs = {pc for pc, _ in f.instrs}
        alts = sorted({a for a in f.alts if a is not None and a != f.addr and a in addrs})
        labels = set(f.jlabels) & addrs
        labels.update(alts)
        # Pre-pass: branch targets inside the function become labels.
        for i, (pc, w) in enumerate(f.instrs):
            k = kind_of(w)
            if k == BRANCH:
                t = branch_target(pc, w)
                if t in addrs: labels.add(t)
            elif k == JUMP:
                t = jump_target(pc, w)
                if t in addrs: labels.add(t)
        # A label on a delay slot needs a label after it so fallthrough skips the copy.
        for i, (pc, w) in enumerate(f.instrs):
            if kind_of(w) != SIMPLE and pc + 4 in labels:
                labels.add(pc + 8)

        name = self.mod.cname(f.addr)
        hook = f"    rc_hook(c, {f.hook[0]}, {u32(f.hook[1])}, {u32(f.hook[2])});" if f.hook is not None else None
        post = f" rc_hook_exit(c, {f.hook[0]});" if f.hook is not None and f.hook_exit else ""
        if alts:
            out = [f"static void {name}_body(Cpu *c, uint32_t entry) {{", "    uint32_t *const r = c->r;",
                   "    switch (entry) { " + " ".join(f"case {u32(a)}: goto L_{a:08X};" for a in alts) + " default: break; }"]
        elif post:   # the body, then a wrapper that runs the hooks around it
            out = [f"static void {name}_inner(Cpu *c) {{", "    uint32_t *const r = c->r;"]
        else:
            out = [f"void {name}(Cpu *c) {{", "    uint32_t *const r = c->r;"]
            if hook: out.append(hook)
        jtargets = sorted(f.jlabels & addrs)

        def goto_or_tail(t):
            return f"goto L_{t:08X};" if t in addrs else self.tail(t)

        def delay_code(i):
            if i + 1 >= len(f.instrs):
                return ""
            pc, w = f.instrs[i + 1]
            if kind_of(w) != SIMPLE:
                st.branch_in_delay += 1
                return f"/* branch in delay slot at {pc:08X} not supported */ recomp_invalid(c, {u32(pc)}, {u32(w)});"
            return simple(pc, w, st)

        # Timing: every basic block adds its instruction count to c->cycles;
        # backward branches (loops) check whether a hardware event is due.
        pending = 0

        def flush():
            nonlocal pending
            if pending:
                out.append(f"    RC_CYCLES({pending});")
            pending = 0

        def goto_checked(t, pc):
            if t in addrs and t <= pc:
                return f"{{ RC_CHECK(); goto L_{t:08X}; }}"
            return goto_or_tail(t)

        skip = -1
        for i, (pc, w) in enumerate(f.instrs):
            st.instrs += 1
            if i == skip:  # delay slot, already emitted with its branch (and labelled there if needed)
                continue
            if pc in labels:
                flush()
                out.append(f"L_{pc:08X}:;")
            k = kind_of(w)
            pending += 1
            if k == SIMPLE:
                code = simple(pc, w, st)
                if code:
                    out.append("    " + code)
                continue
            d = delay_code(i)
            if i + 1 < len(f.instrs):
                pending += 1
            ret = u32(pc + 8)
            op, rs, rt, rd, *_ = fields(w)
            flush()
            if k == BRANCH:
                t = branch_target(pc, w)
                lines = [f"uint32_t cond = {branch_cond(w)};"]
                if regimm_links(w):
                    lines.append(f"r[31] = {ret};")
                if d: lines.append(d)
                if regimm_links(w):
                    lines.append(f"if (cond) {self.call(t)}")
                else:
                    lines.append(f"if (cond) {goto_checked(t, pc)}")
                out.append("    { " + " ".join(lines) + " }")
            elif k == JUMP:
                out.append(f"    {{ {d} {goto_checked(jump_target(pc, w), pc)} }}")
            elif k == JAL:
                out.append(f"    {{ r[31] = {ret}; {d} {self.call(jump_target(pc, w))} }}")
            elif k == JR:
                if rs == 31:
                    out.append(f"    {{ {d} return; }}")
                else:
                    cases = " ".join(f"case {u32(t)}: goto L_{t:08X};" for t in jtargets)
                    st.dyn_jumps += 1
                    out.append(f"    {{ uint32_t t = r[{rs}]; {d} RC_CHECK(); switch (t) {{ {cases} "
                               f"default: recomp_jump(c, t); return; }} }}")
            elif k == JALR:
                st.dyn_calls += 1
                link = f"r[{rd}] = {ret}; " if rd else ""
                out.append(f"    {{ uint32_t t = r[{rs}]; {link}{d} recomp_call(c, t); }}")
            skip = i + 1
            if pc + 4 in labels:  # something branches straight to the delay slot
                out.append(f"    goto L_{pc + 8:08X};")
                out.append(f"L_{pc + 4:08X}:;")
                if d: out.append("    " + d)
        # Falling off the end continues in whatever follows.
        flush()
        if f.end in labels:
            out.append(f"L_{f.end:08X}:;")
        out.append(f"    {self.tail(f.end)}")
        out.append("}")
        if alts:
            for a in [f.addr] + alts:
                pre = f"rc_hook(c, {f.hook[0]}, {u32(f.hook[1])}, {u32(f.hook[2])}); " if (f.hook is not None and a == f.addr) else ""
                out.append(f"void {self.mod.cname(a)}(Cpu *c) {{ {pre}{name}_body(c, {u32(a)});{post if a == f.addr else ''} }}")
        elif post:
            out.append(f"void {name}(Cpu *c) {{\n{hook}\n    {name}_inner(c);{post}\n}}")
        return "\n".join(out)


def write_module(gen: Gen, out_dir: str) -> None:
    mod = gen.mod
    os.makedirs(out_dir, exist_ok=True)
    entries = []  # (addr, cname, func, entry)
    for f in mod.funcs:
        entries.append((f.addr, f, f.addr))
        for a in f.alts:
            if a is not None and a != f.addr:
                entries.append((a, f, a))
    bodies = []
    for f in mod.funcs:
        gen.st.funcs += 1
        bodies.append(gen.function(f))
    protos = [f"void {mod.cname(a)}(Cpu *c);" for a, _, _ in entries]
    header = os.path.join(out_dir, f"{mod.prefix}_funcs.h")
    with open(header, "w", encoding="utf-8", newline="\n") as fh:
        fh.write("/* Generated by tools/recomp/recomp.py. Do not edit. */\n#pragma once\n#include \"recomp.h\"\n\n")
        fh.write("\n".join(protos) + "\n")
        if gen.externs:
            fh.write("\n/* resident functions in other modules */\n")
            fh.write("\n".join(f"void {n}(Cpu *c);" for n in sorted(gen.externs)) + "\n")
        fh.write(f"\nextern const RecompFuncEntry {mod.sym}_funcs[];\nextern const unsigned {mod.sym}_funcs_count;\n")
        fh.write(f"extern const RecompSig {mod.sym}_sig[];\nextern const unsigned {mod.sym}_sig_count;\n")
    for n in range(0, len(bodies), FUNCS_PER_FILE):
        path = os.path.join(out_dir, f"{mod.prefix}_{n // FUNCS_PER_FILE:03}.c")
        with open(path, "w", encoding="utf-8", newline="\n") as fh:
            fh.write(f"/* Generated by tools/recomp/recomp.py. Do not edit. */\n#include \"{mod.prefix}_funcs.h\"\n\n")
            fh.write("\n\n".join(bodies[n:n + FUNCS_PER_FILE]) + "\n")
    with open(os.path.join(out_dir, f"{mod.prefix}_table.c"), "w", encoding="utf-8", newline="\n") as fh:
        fh.write(f"/* Generated by tools/recomp/recomp.py. Do not edit. */\n#include \"{mod.prefix}_funcs.h\"\n\n")
        fh.write(f"const RecompFuncEntry {mod.sym}_funcs[] = {{\n")
        for a, _, _ in sorted(entries, key=lambda e: e[0]):
            fh.write(f"    {{ 0x{a:08X}u, {mod.cname(a)} }},\n")
        fh.write(f"}};\nconst unsigned {mod.sym}_funcs_count = {len(entries)};\n")
        # Fingerprint: 16 instruction words spread over the module, skipping
        # nops and stack-pointer adjustments (common to every module).
        words = [(pc, w) for f in mod.funcs for pc, w in f.instrs
                 if w != 0 and (w >> 16) not in (0x27BD, 0xAFBF, 0x8FBF) and w != 0x03E00008]
        step2 = max(1, len(words) // 16)
        sig = words[step2 // 2::step2][:16]
        if len(words) < 256:   # so little code can also be part of another module: add its pointer table
            sig += sorted(mod.pointers)[:16]
        fh.write(f"\nconst RecompSig {mod.sym}_sig[] = {{\n")
        for pc, w in sig:
            fh.write(f"    {{ 0x{pc:08X}u, 0x{w:08X}u }},\n")
        fh.write(f"}};\nconst unsigned {mod.sym}_sig_count = {len(sig)};\n")


def read_entries(path: str) -> list[int]:
    out = []
    for line in open(path, encoding="utf-8"):
        line = line.split("#")[0].strip()
        if line:
            out.append(int(line, 16))
    return out


def read_hook_ids(path: str) -> dict:
    """#define HOOK_NAME N lines of the runtime's hooks.h -> {name: N}."""
    ids = {}
    for line in open(path, encoding="utf-8"):
        m = re.match(r"\s*#define\s+HOOK_(\w+)\s+(\d+)", line)
        if m:
            ids[m.group(1).lower()] = int(m.group(2))
    return ids


def apply_hooks(path: str, mods: list, ids: dict) -> list[str]:
    """Hooks file lines: NAME MODULE ADDRESS [GLOBAL] [exit]. The runtime's rc_hook()
    is called on entry to that function (with exit, rc_hook_exit() also when it
    returns to its caller). GLOBAL is passed to the hook: an
    address (hex), or *PTR+OFF for "the address stored at PTR, plus OFF".
    A name may appear once per module (the same routine in several overlays)."""
    names = []
    for line in open(path, encoding="utf-8"):
        line = line.split("#")[0].split()
        if not line:
            continue
        name, mod_name, addr = line[0], line[1], int(line[2], 16)
        arg, ind = 0, 0xFFFFFFFF
        exit_too = "exit" in line[3:]
        line = [t for t in line if t != "exit"]
        if len(line) > 3:
            g = line[3]
            if g.startswith("*"):
                p, o = g[1:].split("+")
                arg, ind = int(p, 16), int(o, 16)
            else:
                arg = int(g, 16)
        f = next((f for m in mods if m.prefix == mod_name for f in m.funcs if f.addr == addr), None)
        if f is None:
            print(f"warning: hook {name}: no function {mod_name}:{addr:08X}")
            continue
        if name not in ids:
            raise SystemExit(f"hook {name}: not in the runtime's hook list (src/runtime/hooks.h)")
        if name not in names:
            names.append(name)
        f.hook = (ids[name], arg, ind)
        f.hook_exit = exit_too
        print(f"hook {name}: {mod_name}:{addr:08X}{' (and exit)' if exit_too else ''}")
    return names


def main(argv: list[str]) -> None:
    args = argv[1:]
    extra = []
    hooks_file = ids_file = None
    global NAMESPACE
    while len(args) >= 2 and args[0] in ("-e", "-H", "-k", "-n"):
        if args[0] == "-e":
            extra += read_entries(args[1])
        elif args[0] == "-H":
            hooks_file = args[1]
        elif args[0] == "-k":
            ids_file = args[1]
        else:
            NAMESPACE = args[1]
        args = args[2:]
    if hooks_file and not ids_file:
        raise SystemExit("-H needs -k (the runtime's hooks.h)")
    if len(args) < 2:
        raise SystemExit(__doc__)
    out_root = args[0]
    mods = []
    for spec in args[1:]:
        parts = spec.split(":")
        # asm_dir may contain a Windows drive letter; resident flag is the last part.
        resident = parts[-1] == "resident"
        if resident:
            parts = parts[:-1]
        mods.append(Module(parts[0], ":".join(parts[1:]), resident))
    for m in mods:
        parse_module(m)
    # Functions reached only through pointers (e.g. library jump tables) are
    # often merged by splat into the function before them. Give every
    # instruction that follows an unconditional jump + delay slot (skipping
    # padding) its own entry point; they share the function's body.
    for m in mods:
        for f in m.funcs:
            ins = f.instrs
            for i in range(len(ins) - 2):
                w = ins[i][1]
                # jr reg, j target, or b (beq $zero,$zero): control never falls through
                if not ((w & 0xFC1FFFFF) == 0x00000008 or (w >> 26) == 2 or (w >> 16) == 0x1000):
                    continue
                j = i + 2
                while j < len(ins) and ins[j][1] == 0:
                    j += 1
                if j < len(ins) and ins[j][0] not in f.alts:
                    f.alts.append(ins[j][0])
    # Every direct call target (jal) becomes an entry point of the function
    # containing it, in its own module or in the resident one.
    for m in mods:
        for f in m.funcs:
            for pc, w in f.instrs:
                if (w >> 26) == 3:
                    t = jump_target(pc, w)
                    for m2 in mods:
                        if m2 is not m and not (m2.resident or m2 is m):
                            continue
                        for f2 in m2.funcs:
                            if f2.addr < t < f2.end and t not in f2.alts:
                                f2.alts.append(t)
    # So does every address in a module's data that lies inside a function (its own or a
    # resident one): function pointer tables also reach functions splat merged into a
    # neighbour that ends in a call which never returns. Jump table targets stay labels.
    for m in mods:
        for m2 in mods:
            if m2 is not m and not m2.resident:
                continue
            starts = [f.addr for f in m2.funcs]
            for a in sorted(m.data_words):
                i = bisect.bisect_right(starts, a) - 1
                if i < 0:
                    continue
                f = m2.funcs[i]
                if f.addr < a < f.end and a not in f.jlabels and a not in f.alts:
                    f.alts.append(a)
                    m2.from_data += 1
    for a in extra:
        hits = [f for m in mods for f in m.funcs if f.addr < a < f.end]
        if not hits:
            print(f"warning: extra entry {a:08X} is not inside any function")
        for f in hits:
            if a not in f.alts:
                f.alts.append(a)
    if hooks_file:
        apply_hooks(hooks_file, mods, read_hook_ids(ids_file))
    os.makedirs(out_root, exist_ok=True)
    for m in mods:
        gen = Gen(m, mods)
        write_module(gen, out_root)
        s = gen.st
        print(f"{m.prefix}: {s.funcs} functions, {s.instrs} instructions, "
              f"{m.from_data} entries from data, {s.dyn_calls} dynamic calls, {s.dyn_jumps} dynamic jumps, "
              f"{s.invalid} invalid instructions, {s.branch_in_delay} branches in delay slots")
    # Registry of every module, for the runtime's overlay slots.
    with open(os.path.join(out_root, "recomp_modules.c"), "w", encoding="utf-8", newline="\n") as fh:
        fh.write("/* Generated by tools/recomp/recomp.py. Do not edit. */\n#include \"recomp.h\"\n")
        for m in mods:
            fh.write(f"#include \"{m.prefix}_funcs.h\"\n")
        reg = f"{NAMESPACE}_modules" if NAMESPACE else "recomp_modules"
        fh.write(f"\nconst RecompModule {reg}[] = {{\n")
        for m in mods:
            fh.write(f"    {{\"{m.prefix}\", {int(m.resident)}, {m.sym}_funcs, &{m.sym}_funcs_count, "
                     f"{m.sym}_sig, &{m.sym}_sig_count}},\n")
        fh.write(f"}};\nconst unsigned {reg[:-1]}_count = {len(mods)};\n")


if __name__ == "__main__":
    main(sys.argv)
