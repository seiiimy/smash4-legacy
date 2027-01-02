"""Writes one C++ function per Wii U function.

From Melee Unlocked port/recomp/emit.py (GPL-3.0-or-later) without its Melee, Slippi and Gecko parts.
What each instruction does lives in runtime/ppc/ppc.h; tests/oracle checks it against Dolphin.
"""
from gekko import decode


def R(n): return "c.r[%d]" % n
def F0(n): return "c.f[%d].ps0" % n
def F1(n): return "c.f[%d].ps1" % n
def U0(n): return "c.f[%d].u0" % n
def U1(n): return "c.f[%d].u1" % n
def hexs(v): return "0x%Xu" % (v & 0xFFFFFFFF)
def fname(a): return "f_%08X" % a


def imm(v):
    return "+ %du" % v if v >= 0 else "- %du" % -v


def ea_d(f, key="simm"):
    return hexs(f[key]) if f["ra"] == 0 else "(%s %s)" % (R(f["ra"]), imm(f[key]))


def ea_x(f):
    return R(f["rb"]) if f["ra"] == 0 else "(%s + %s)" % (R(f["ra"]), R(f["rb"]))


def mask(mb, me):
    m = (0xFFFFFFFF >> mb) ^ (0x7FFFFFFF >> me)
    return ~m & 0xFFFFFFFF if me < mb else m


def cond(bo, bi):
    parts = []
    if not bo & 4:
        parts.append("--c.ctr %s 0" % ("==" if bo & 2 else "!="))
    if not bo & 16:
        parts.append("%s(c.cr[%d] & %d)" % ("" if bo & 8 else "!", bi >> 2, 8 >> (bi & 3)))
    return " && ".join(parts)


# (a, b, k) of the sum each instruction computes, as text; "~" because subtraction adds the complement
CARRY = {"addc": ("{a}", "{b}", "0u"), "adde": ("{a}", "{b}", "c.ca"), "addze": ("{a}", "0u", "c.ca"),
         "addme": ("{a}", "0xFFFFFFFFu", "c.ca"), "subfc": ("~{a}", "{b}", "1u"), "subfe": ("~{a}", "{b}", "c.ca"),
         "subfze": ("~{a}", "0u", "c.ca"), "subfme": ("~{a}", "0xFFFFFFFFu", "c.ca")}
LOGIC = {"and": "{s} & {b}", "or": "{s} | {b}", "xor": "{s} ^ {b}", "nand": "~({s} & {b})", "nor": "~({s} | {b})",
         "eqv": "~({s} ^ {b})", "andc": "{s} & ~{b}", "orc": "{s} | ~{b}"}
CROPS = {"crand": "a & b", "cror": "a | b", "crxor": "a ^ b", "crnand": "!(a & b)", "crnor": "!(a | b)",
         "creqv": "!(a ^ b)", "crandc": "a & !b", "crorc": "a | !b"}
LOADS = {"w": "ppc::ld32(c, m, %s)", "b": "ppc::ld8(c, m, %s)", "h": "ppc::ld16(c, m, %s)",
         "ha": "(uint32_t)(int32_t)(int16_t)ppc::ld16(c, m, %s)"}
STORES = {"w": "ppc::st32(c, m, %s, %s);", "b": "ppc::st8(c, m, %s, %s);", "h": "ppc::st16(c, m, %s, %s);"}
IGNORED = {"tlbie", "tlbsync", "sync", "isync", "eieio", "dcbst", "dcbf", "dcbt", "dcbtst", "dcbi", "icbi"}
PRIVILEGED = {"rfi", "mfmsr", "mtmsr", "mfsr", "mfsrin", "mtsr", "mtsrin", "dcbz_l"}
MADD = {"madd": ("ppc::madd", ""), "msub": ("ppc::msub", ""), "nmadd": ("ppc::madd", "ppc::negated"), "nmsub": ("ppc::msub", "ppc::negated")}


class Unsupported(Exception):
    pass


# Each of these instructions writes *both* lanes. They widen binary32,
# or read a quantized integer of at most 16 bits scaled by a power of two.
# The low 29 fraction bits are zero even for widened NaN payloads. All
# nonzero finite values are normal binary64, so f25 is exactly identity.
WIDENED = frozenset("""
    lfs lfsu lfsx lfsux psq_l psq_lu psq_lx psq_lux
    fadds fsubs fdivs fmuls fmadds fmsubs fnmadds fnmsubs frsp
    ps_add ps_sub ps_div ps_mul ps_muls0 ps_muls1 ps_madd ps_msub
    ps_nmadd ps_nmsub ps_madds0 ps_madds1 ps_sum0 ps_sum1 ps_rsqrte
""".split())
# Keep facts only across known non-writers. Calls, branches, unknown
# operations and partial FPR writes all end the proof conservatively.
PRESERVE = frozenset("""
    add addi addis subf or ori oris xor xori xoris and rlwinm
    cmp cmpl cmpi cmpli fcmpu fcmpo lwz lbz lhz lha stw stb sth
    stfs stfd psq_st psq_stu psq_stx psq_stux
""".split())

# Same tie handling and original NaN arguments as ppc::madds/msubs.
# This helper is included only in units using the optional specialization.
WIDE_MAC = """
template<bool subtract>
static inline double wide_mac(double a, double k, double b) {
  const double addend = subtract ? -b : b;
  const double r = std::fma(a, k, addend);
  if (S4_LIKELY(r == r && (ppc::bits(r) & 0x1FFFFFFFull) != 0x10000000ull)) return r;
  return r == r ? ppc::fix_tie(r, a, k, addend) : ppc::nan_result(a, b, k);
}
"""


# Static data flow for a single basic block. Updating memory forms, branches,
# imports, traps and unknown instructions are barriers. Track actual address
# dependencies, including indexed RB=0 (which reads r0) and literal RA=0.
_WORD_READ = {"lwz", "lwzx", "lfs", "lfsx"}
_WORD_STORE = {"stw", "stwx", "stfs", "stfsx", "psq_st", "psq_stx"}
_WORD_RD = {"addi", "addis", "add", "subf", "mulli", "lwz", "lwzx", "lbz", "lbzx", "lhz", "lhzx"}
_WORD_RA = {"rlwinm", "rlwimi", "rlwnm", "or", "ori", "oris", "xor", "xori", "xoris", "and"}
_WORD_KEEP = frozenset("""
    cmp cmpl cmpi cmpli lfs lfsx lfd lfdx psq_l psq_lx
    fadd fadds fsub fsubs fmul fmuls fmadd fmadds fmsub fmsubs fmr frsp
    ps_add ps_sub ps_mul ps_madd ps_msub ps_mr ps_merge00 ps_merge01 ps_merge10 ps_merge11
""".split())


def _word_reuse(code, labels):
    # read address -> (PC, live address registers, intervening store PC)
    seen, matches, stores = {}, {}, {}
    for pc, ins in code:
        if pc in labels:
            seen.clear()
        if ins is None:
            seen.clear()
            continue
        op, f = ins.op, ins.f
        if op in _WORD_STORE:
            # Prefer a scalar reload to tracking two interfering stores.
            seen = {k: (src, deps, pc) for k, (src, deps, prev) in seen.items() if prev is None}
            if seen:
                ea = ea_x(f) if op.endswith("x") else ea_d(f, "simm12" if op == "psq_st" else "simm")
                stores[pc] = (ea, 8 if op.startswith("psq_") else 4)
            continue
        if op in _WORD_READ:
            indexed = op.endswith("x")
            ea = ea_x(f) if indexed else ea_d(f)
            key = (op, ea)
            if key in seen:
                src, _, store = seen[key]
                matches[pc] = (src, store, ea, f["rd"], op.startswith("lf"))
            deps = {f["ra"]} if f["ra"] else set()
            if indexed:
                deps.add(f["rb"])
            seen[key] = (pc, deps, None)
        if op in _WORD_RD or op in _WORD_RA:
            reg = f["rd" if op in _WORD_RD else "ra"]
            seen = {k: v for k, v in seen.items() if reg not in v[1]}
        elif op not in _WORD_KEEP:
            seen.clear()

    # One scope per connected set of live ranges. No branch target can enter
    # after a declaration and no temporary lives across a poll or a call.
    before, after, replace = {}, {}, {}
    ranges = []
    for src, end in sorted((data[0], pc) for pc, data in matches.items()):
        if ranges and ranges[-1][1] >= src:
            ranges[-1][1] = max(ranges[-1][1], end)
        else:
            ranges.append([src, end])
    for first, last in ranges:
        before[first] = "{ "
        after[last] = " }"
    for pc, (src, store, ea, rd, fp) in matches.items():
        d = code[(src-code[0][0])//4][1].f["rd"]
        saved = f"word_{src:x}"
        ty, value = ("uint64_t", U0(d)) if fp else ("uint32_t", R(d))
        after[src] = f" const {ty} {saved} = {value};"
        guard = f"{ea} <= ppc::RAM_SIZE - 4u"
        if store is not None:
            addr, width = stores[store]
            write = f"write_{store:x}"
            before[store] = f"const uint32_t {write} = {addr}; "
            # The store has already succeeded. Eight bytes covers all paired
            # quantizers and W values. Fall back for mapped and wrapped ranges.
            guard += (f" && {write} <= ppc::RAM_SIZE - {width}u"
                      f" && ({ea} + 4u <= {write} || {write} + {width}u <= {ea})")
        # lfs writes identical lanes. Copy the original bits even for a
        # signaling NaN. Never replace a quantized read or a memory write.
        dst = f"{U0(rd)} = {U1(rd)}" if fp else R(rd)
        replace[pc] = f"if ({guard}) {{ {dst} = {saved}; }} else "
    return before, after, replace


class Emitter:
    def __init__(self, program, *, widened_single=False, multi_transfer=False, batch_reverse=False,
                 adjacent_psq_stores=False, adjacent_psq_loads=False, paired_products=False, reuse_words=False):
        self.p = program
        self.widened_single = widened_single
        self.multi_transfer = multi_transfer
        self.batch_reverse = batch_reverse
        self.uses_reverse = False
        self.adjacent_ops = set()
        if adjacent_psq_stores:
            self.adjacent_ops.add("psq_st")
        if adjacent_psq_loads:
            self.adjacent_ops.add("psq_l")
        self.adjacent_sites = {"psq_st": 0, "psq_l": 0}
        self.paired_products = paired_products
        self.product_sites = 0
        self.reuse_words = reuse_words
        self.reuse_sites = 0
        self.wide = set()
        self.uses_wide_mac = False
        self.used = set()        # functions named in the current file
        self.used_imports = set()
        self.float_records = 0   # fadd. and friends: they read status bits we do not track

    def _reverse_prefix(self, code, pos):
        # Only recognize an in-place word swap with three independent
        # registers and a direct, non-linking CR0.NE branch back by 12.
        if pos + 4 > len(code):
            return None
        (_, load), (_, dec), (_, store), (pc, branch) = code[pos:pos+4]
        if not dec or not store or not branch:
            return None
        if (load.op, dec.op, store.op, branch.op) != ("lwzu", "addic_rc", "stwbrx", "bc"):
            return None
        base, scratch, count = load.f["ra"], load.f["rd"], dec.f["rd"]
        if not base or len({base, scratch, count}) != 3:
            return None
        if load.f["simm"] != 4 or dec.f["simm"] != -1 or dec.f["ra"] != count:
            return None
        if store.f["ra"] or store.f["rb"] != base or store.f["rs"] != scratch or store.f["rc"]:
            return None
        if branch.raw != 0x4082fff4 or self.p.branch_target(pc, branch.raw) != code[pos][0]:
            return None
        self.uses_reverse = True
        return f"ppc::reverse_lc_prefix(c, {R(base)}, {R(count)});"

    @staticmethod
    def _adjacent_transfers(first, second):
        # Only D-form, non-updating, two-lane transfers with the same base
        # and GQR index zero. The register's contents remain dynamic.
        if second is None or second.op != first.op:
            return None
        a, b = first.f, second.f
        if a["ra"] != b["ra"] or a["w"] or b["w"] or a["i"] or b["i"]:
            return None
        delta = b["simm12"] - a["simm12"]
        if abs(delta) != 8:
            return None
        low = ea_d(a if delta > 0 else b, "simm12")
        descending = "true" if delta < 0 else "false"
        kind = "loads" if first.op == "psq_l" else "stores"
        return f'ppc::adjacent_psq_{kind}<{descending}>(c, m, {low}, {a["fd"]}, {b["fd"]});'

    @staticmethod
    def _products(first, second, last):
        if second is None or last is None or second.op != "ps_mul" or last.op != "ps_add":
            return None
        if first.rc or second.rc or last.rc:
            return None
        x, y, z = first.f, second.f, last.f
        if x["fb"] or y["fb"] or z["fc"]:  # unused fields
            return None
        d, e = x["fd"], y["fd"]
        if d in (e, y["fa"], y["fc"]) or {z["fa"], z["fb"]} != {d, e}:
            return None
        reverse = "true" if z["fa"] == e else "false"
        return (f'ppc::try_paired_products<{reverse}>(c, {d}, {e}, {z["fd"]}, '
                f'{x["fa"]}, {x["fc"]}, {y["fa"]}, {y["fc"]})')

    # ---- one function ----
    def function(self, index):
        self.wide.clear()
        p = self.p
        lo, hi = p.start[index], p.end[index]
        entries = sorted(p.entries.get(index, ()))
        self.switch = sorted(p.switch.get(index, ()))
        self.lo, self.hi = lo, hi
        labels = set(entries) | set(self.switch)
        sec = p.rpx.code_section(lo)
        words = p.rpx.words[sec.addr]
        code = [(a, decode(a, words[(a - sec.addr) >> 2])) for a in range(lo, hi, 4)]
        for a, i in code:
            if i is not None and i.op in ("b", "bc") and not i.lk:
                t = p.branch_target(a, i.raw)
                if lo <= t < hi:
                    labels.add(t)
        # Where a setjmp called here returns to: longjmp comes back through these (see ppc.h, LongJump)
        self.leaves_by_jump = index in p.longjmp
        self.returns = sorted(a + 4 for a, i in code if i is not None and i.op == "b" and i.lk and p.branch_target(a, i.raw) in p.setjmp)
        labels.update(self.returns)
        if self.reuse_words:
            before, after, reuse = _word_reuse(code, labels)
            self.reuse_sites += len(reuse)
        out = ["void %s(ppc::Context& __restrict c, uint8_t* __restrict m) {" % fname(lo)]
        if self.returns:
            out.append("  uint32_t kept = 0; for (;;) try {")
        if entries or self.returns:
            out.append("  if (c.entry) { const uint32_t e = c.entry; c.entry = 0; switch (e) { %s } ppc::fatal(c, \"bad entry\", e); }"
                       % " ".join("case %s: goto L_%08X;" % (hexs(e), e) for e in sorted(set(entries) | set(self.returns))))
        bad = []
        last = None
        instructions = iter(code)
        for a, i in instructions:
            if a in labels:
                self.wide.clear()
                out.append("L_%08X:;" % a)
            if i is None:
                self.wide.clear()
                # A word nothing can run into is data placed between functions, not a missing instruction.
                if a in labels or a == lo or last is None or not self._ends(last):
                    bad.append(a)
                out.append("  ppc::fatal(c, \"undecodable instruction\", %s);" % hexs(a))
                continue
            if (self.paired_products and i.op == "ps_mul" and a + 8 < hi
                    and a + 4 not in labels and a + 8 not in labels):
                pos = (a-lo)//4
                attempt = self._products(i, code[pos+1][1], code[pos+2][1])
                if attempt:
                    self.product_sites += 1
                    out.append(f"  if (!{attempt}) {{")
                    # Scalar fallback keeps both addend order and every intermediate.
                    # The same three destinations become widened on the fast path.
                    for addr, op in ((a, i), next(instructions), next(instructions)):
                        out.append("    " + self.insn(addr, op))
                        if self.widened_single:
                            self.wide.add(op.f["fd"])
                        last = op
                    out.append("  }")
                    continue
            if i.op in self.adjacent_ops and a + 4 < hi and a + 4 not in labels:
                pair = self._adjacent_transfers(i, code[(a-lo)//4 + 1][1])
                if pair:
                    # Never consume a second entry, branch target or switch case.
                    self.adjacent_sites[i.op] += 1
                    out.append("  " + pair)
                    _, last = next(instructions)
                    if self.widened_single and i.op == "psq_l":
                        # Both lanes of each destination are written before
                        # execution continues, including on the scalar path.
                        self.wide.update((i.f["fd"], last.f["fd"]))
                    continue
            if self.batch_reverse and a in labels and i.op == "lwzu":
                prefix = self._reverse_prefix(code, (a - lo) // 4)
                if prefix:
                    out.append("  " + prefix)
            text = self.insn(a, i)
            if self.reuse_words:
                text = before.get(a, "") + reuse.get(a, "") + text + after.get(a, "")
            if self.widened_single:
                # Update after emission. The destination may alias an input.
                if i.op in WIDENED:
                    self.wide.add(i.f["fd"])
                elif i.op not in PRESERVE:
                    self.wide.clear()
            if text:
                out.append("  " + text)
            last = i
        if last is None or not self._ends(last):
            out.append("  " + self._tail(hi))      # runs on into the next function
        if self.returns:
            out.append("  return; } catch (const ppc::LongJump&) { if (c.r[1] != kept || !(%s)) throw; c.entry = c.lr; }"
                       % " || ".join("c.lr == %s" % hexs(r) for r in self.returns))
        out.append("}")
        for e in entries:
            out.append("void %s(ppc::Context& c, uint8_t* m) { c.entry = %s; %s(c, m); }" % (fname(e), hexs(e), fname(lo)))
        return "\n".join(out) + "\n", bad

    @staticmethod
    def _ends(i):
        if i.op == "b":
            return not i.lk
        return i.op in ("bclr", "bcctr") and not i.lk and (i.f["bo"] & 0x14) == 0x14

    # ---- calls ----
    def _go(self, t):
        """Runs the function at t."""
        imp = self.p.rpx.import_at.get(t)
        if imp is not None:
            self.used_imports.add(imp)
            return "imports[%d](c, m);" % imp
        i = self.p.index_of(t)
        if t in self.p.is_start or (i is not None and t in self.p.entries.get(i, ())):
            self.used.add(t)
            return "%s(c, m);" % fname(t)
        return "ppc::call(c, m, %s);" % hexs(t)     # not code we know: the runtime reports it

    def _call(self, a, target):
        return "c.lr = %s; %s ppc::returned(c, %s);" % (hexs(a + 4), target, hexs(a + 4))

    def _tail(self, t):
        return self._go(t) + " return;"

    def _jump(self, a, t):
        if self.lo <= t < self.hi:
            return ("ppc::backedge(c); " if t <= a else "") + "goto L_%08X;" % t
        return self._tail(t)

    @staticmethod
    def _if(f, body):
        k = cond(f["bo"], f["bi"])
        return "if (%s) { %s }" % (k, body) if k else body

    # ---- one instruction ----
    def insn(self, a, i):
        op, f = i.op, i.f
        rd, ra, rb, rs = R(f["rd"]), R(f["ra"]), R(f["rb"]), R(f["rs"])
        ra0 = "0u" if f["ra"] == 0 else ra
        rec = lambda d: " ppc::cr0(c, %s);" % d if i.rc else ""

        # ---- branches ----
        if op == "b":
            t = self.p.branch_target(a, i.raw)
            if not i.lk:
                return self._jump(a, t)
            if t == a + 4:                           # only reads its own address
                return "c.lr = %s;" % hexs(t)
            if t in self.p.setjmp:
                return "kept = c.r[1]; " + self._call(a, self._go(t))
            return self._call(a, self._go(t))
        if op == "bc":
            t = self.p.branch_target(a, i.raw)
            if not i.lk:
                return self._if(f, self._jump(a, t))
            # LR is written whether or not the branch is taken
            if t == a + 4:
                return self._if(f, ";") + " c.lr = %s;" % hexs(t)
            return "c.lr = %s; " % hexs(a + 4) + self._if(f, self._go(t) + " ppc::returned(c, %s);" % hexs(a + 4))
        if op == "bclr":
            if i.lk:
                return "{ const uint32_t t = c.lr & ~3u; c.lr = %s; %s }" % (hexs(a + 4), self._if(f, "ppc::call(c, m, t);"))
            return self._if(f, "throw ppc::LongJump{};" if self.leaves_by_jump else "return;")
        if op == "bcctr":
            if i.lk:
                return "c.lr = %s; " % hexs(a + 4) + self._if(f, "ppc::call(c, m, c.ctr & ~3u); ppc::returned(c, %s);" % hexs(a + 4))
            body = "ppc::call(c, m, c.ctr & ~3u); return;"
            if self.switch:
                body = "switch (c.ctr & ~3u) { %s } %s" % (
                    " ".join("case %s: goto L_%08X;" % (hexs(t), t) for t in self.switch), body)
            return self._if(f, body)

        # ---- integer ----
        if op == "addi": return "%s = %s %s;" % (rd, ra0, imm(f["simm"]))
        if op == "addis": return "%s = %s + %s;" % (rd, ra0, hexs(f["simm"] << 16))
        if op in ("addic", "addic_rc"):
            return "%s = ppc::addc(c, %s, %s, 0u);%s" % (rd, ra, hexs(f["simm"]), rec(rd))
        if op == "subfic": return "%s = ppc::addc(c, ~%s, %s, 1u);" % (rd, ra, hexs(f["simm"]))
        if op == "mulli": return "%s = %s * %s;" % (rd, ra, hexs(f["simm"]))
        if op == "cmpi": return "ppc::cr_set_s(c, %d, (int32_t)%s, %d);" % (f["crfd"], ra, f["simm"])
        if op == "cmpli": return "ppc::cr_set_u(c, %d, %s, %s);" % (f["crfd"], ra, hexs(f["uimm"]))
        if op == "cmp": return "ppc::cr_set_s(c, %d, (int32_t)%s, (int32_t)%s);" % (f["crfd"], ra, rb)
        if op == "cmpl": return "ppc::cr_set_u(c, %d, %s, %s);" % (f["crfd"], ra, rb)
        if op == "ori": return "" if i.raw == 0x60000000 else "%s = %s | %s;" % (ra, rs, hexs(f["uimm"]))
        if op == "oris": return "%s = %s | %s;" % (ra, rs, hexs(f["uimm"] << 16))
        if op == "xori": return "%s = %s ^ %s;" % (ra, rs, hexs(f["uimm"]))
        if op == "xoris": return "%s = %s ^ %s;" % (ra, rs, hexs(f["uimm"] << 16))
        if op == "andi_rc": return "%s = %s & %s;%s" % (ra, rs, hexs(f["uimm"]), rec(ra))
        if op == "andis_rc": return "%s = %s & %s;%s" % (ra, rs, hexs(f["uimm"] << 16), rec(ra))
        if op in ("twi", "tw"):
            return "if (ppc::traps(%d, %s, %s)) ppc::fatal(c, \"trap\", %s);" % (
                f["to"], ra, hexs(f["simm"]) if op == "twi" else rb, hexs(a))
        if op in CARRY:
            x, y, k = (s.format(a=ra, b=rb) for s in CARRY[op])
            if i.oe:
                return "{ const uint32_t a = %s, b = %s, k = %s; %s = ppc::addc(c, a, b, k); ppc::set_ov(c, ppc::add_overflows(a, b, k));%s }" % (x, y, k, rd, rec(rd))
            return "%s = ppc::addc(c, %s, %s, %s);%s" % (rd, x, y, k, rec(rd))
        if op in ("add", "subf", "neg", "mullw", "divw", "divwu"):
            value, over = {
                "add": ("a + b", "ppc::add_overflows(a, b, 0u)"),
                "subf": ("b - a", "ppc::add_overflows(~a, b, 1u)"),
                "neg": ("0u - a", "a == 0x80000000u"),
                "mullw": ("a * b", "ppc::mul_overflows(a, b)"),
                "divw": ("ppc::divw(a, b)", "ppc::divw_overflows(a, b)"),
                "divwu": ("ppc::divwu(a, b)", "b == 0")}[op]
            ov = " ppc::set_ov(c, %s);" % over if i.oe else ""
            b = "" if op == "neg" else ", b = %s" % rb
            return "{ const uint32_t a = %s%s; %s = %s;%s%s }" % (ra, b, rd, value, ov, rec(rd))
        if op == "mulhw":
            return "%s = (uint32_t)(((int64_t)(int32_t)%s * (int32_t)%s) >> 32);%s" % (rd, ra, rb, rec(rd))
        if op == "mulhwu":
            return "%s = (uint32_t)(((uint64_t)%s * %s) >> 32);%s" % (rd, ra, rb, rec(rd))
        if op in LOGIC:
            if op == "or" and f["rs"] == f["rb"]:
                return "%s = %s;%s" % (ra, rs, rec(ra))
            return "%s = %s;%s" % (ra, LOGIC[op].format(s=rs, b=rb), rec(ra))
        if op == "extsb": return "%s = (uint32_t)(int32_t)(int8_t)%s;%s" % (ra, rs, rec(ra))
        if op == "extsh": return "%s = (uint32_t)(int32_t)(int16_t)%s;%s" % (ra, rs, rec(ra))
        if op == "cntlzw": return "%s = ppc::cntlzw(%s);%s" % (ra, rs, rec(ra))
        if op == "slw": return "%s = (%s & 32) ? 0u : %s << (%s & 31);%s" % (ra, rb, rs, rb, rec(ra))
        if op == "srw": return "%s = (%s & 32) ? 0u : %s >> (%s & 31);%s" % (ra, rb, rs, rb, rec(ra))
        if op == "sraw": return "%s = ppc::sraw(c, %s, %s);%s" % (ra, rs, rb, rec(ra))
        if op == "srawi": return "%s = ppc::srawi(c, %s, %d);%s" % (ra, rs, f["sh"], rec(ra))
        if op in ("rlwinm", "rlwnm", "rlwimi"):
            m = mask(f["mb"], f["me"])
            rot = "std::rotl(%s, %s)" % (rs, "(int)(%s & 31)" % rb if op == "rlwnm" else f["sh"])
            if op != "rlwnm" and f["sh"] == 0:
                rot = rs
            if op == "rlwimi":
                return "%s = (%s & %s) | (%s & %s);%s" % (ra, ra, hexs(~m), rot, hexs(m), rec(ra))
            return "%s = %s%s;%s" % (ra, rot, "" if m == 0xFFFFFFFF else " & " + hexs(m), rec(ra))

        # ---- memory ----
        if op in ("lwbrx", "lhbrx"):
            return "%s = ppc::ld%sr(c, m, %s);" % (rd, "32" if op == "lwbrx" else "16", ea_x(f))
        if op in ("stwbrx", "sthbrx"):
            return "ppc::st%sr(c, m, %s, %s);" % ("32" if op == "stwbrx" else "16", ea_x(f), rs)
        if op == "lwarx": return "%s = ppc::lwarx(c, m, %s);" % (rd, ea_x(f))
        if op == "stwcx": return "ppc::stwcx(c, m, %s, %s);" % (ea_x(f), rs)
        if self.multi_transfer and op in ("lmw", "stmw"):
            first = f["rd" if op == "lmw" else "rs"]
            return "ppc::%s<%d>(c, m, %s);" % (op, first, ea_d(f))
        if op == "lmw":
            return "{ uint32_t ea = %s; for (int i = %d; i < 32; ++i, ea += 4) c.r[i] = ppc::ld32(c, m, ea); }" % (ea_d(f), f["rd"])
        if op == "stmw":
            return "{ uint32_t ea = %s; for (int i = %d; i < 32; ++i, ea += 4) ppc::st32(c, m, ea, c.r[i]); }" % (ea_d(f), f["rs"])
        if op in ("lswi", "stswi"): return "ppc::%s(c, m, %s, %d, %d);" % (op, ra0, f["rd"], f["nb"] or 32)
        if op in ("lswx", "stswx"): return "ppc::%si(c, m, %s, %d, c.string_bytes);" % (op[:-1], ea_x(f), f["rd"])
        if op == "dcbz": return "ppc::dcbz(c, m, %s);" % ea_x(f)
        if op == "stfiwx": return "ppc::st32(c, m, %s, (uint32_t)%s);" % (ea_x(f), U0(f["fs"]))
        if op.startswith("psq_"):
            x = op.rstrip("u").endswith("x") or op.endswith("ux")
            fn = "ppc::psq_load" if op[4] == "l" else "ppc::psq_store"
            if op.endswith("u") or op.endswith("ux"):
                ea = "%s + %s" % (ra, rb) if x else "%s %s" % (ra, imm(f["simm12"]))
                return "{ const uint32_t ea = %s; %s(c, m, ea, %d, %d, %d); %s = ea; }" % (ea, fn, f["fd"], f["w"], f["i"], ra)
            return "%s(c, m, %s, %d, %d, %d);" % (fn, ea_x(f) if x else ea_d(f, "simm12"), f["fd"], f["w"], f["i"])
        plain = self._memory(op, f)
        if plain:
            return plain
        if op in IGNORED:
            return ""

        # ---- condition and special registers ----
        if op == "mcrf": return "c.cr[%d] = c.cr[%d];" % (f["crfd"], f["crfs"])
        if op in CROPS:
            return "{ const uint32_t a = ppc::crbit(c, %d), b = ppc::crbit(c, %d); ppc::crbit_set(c, %d, %s); }" % (
                f["crba"], f["crbb"], f["crbd"], CROPS[op])
        if op == "mfcr": return "%s = ppc::mfcr(c);" % rd
        if op == "mtcrf": return "ppc::mtcrf(c, %s, %s);" % (hexs(f["crm"]), rs)
        if op == "mcrxr": return "c.cr[%d] = (uint8_t)((c.so << 3) | (c.ov << 2) | (c.ca << 1)); c.so = c.ov = c.ca = 0;" % f["crfd"]
        if op == "mfspr": return "%s = %s;" % (rd, self._spr_read(f["spr"]))
        if op == "mtspr": return self._spr_write(f["spr"], rs)
        if op == "mftb": return "%s = ppc::spr_read(c, %d);" % (rd, f["spr"])
        if op == "sc": return "ppc::fatal(c, \"system call\", %s);" % hexs(a)
        if op in PRIVILEGED: return "ppc::fatal(c, \"%s is not for games\", %s);" % (op, hexs(a))

        text = self._float(op, f)
        if i.rc:
            self.float_records += 1
            text += " c.cr[1] = (uint8_t)(c.fpscr >> 28);"
        return text

    def _memory(self, op, f):
        """Plain loads and stores, in their four addressing forms."""
        update = op.endswith("u") or op.endswith("ux")
        indexed = op.endswith("x")
        base = op[:-2] if op.endswith("ux") else op[:-1] if update or indexed else op
        if update:
            ea = "%s + %s" % (R(f["ra"]), R(f["rb"])) if indexed else "%s %s" % (R(f["ra"]), imm(f["simm"]))
            use = "ea"
        else:
            use = ea = ea_x(f) if indexed else ea_d(f)
        d = f["rd"]
        body = {"lwz": lambda: "%s = %s;" % (R(d), LOADS["w"] % use), "lbz": lambda: "%s = %s;" % (R(d), LOADS["b"] % use),
                "lhz": lambda: "%s = %s;" % (R(d), LOADS["h"] % use), "lha": lambda: "%s = %s;" % (R(d), LOADS["ha"] % use),
                "stw": lambda: STORES["w"] % (use, R(d)), "stb": lambda: STORES["b"] % (use, R(d)), "sth": lambda: STORES["h"] % (use, R(d)),
                "lfs": lambda: "%s = %s = ppc::from_single(ppc::ld32(c, m, %s));" % (F0(d), F1(d), use),
                "lfd": lambda: "%s = ppc::ld64(c, m, %s);" % (U0(d), use),
                "stfs": lambda: "ppc::st32(c, m, %s, ppc::to_single(%s));" % (use, F0(d)),
                "stfd": lambda: "ppc::st64(c, m, %s, %s);" % (use, U0(d))}.get(base)
        if body is None:
            return None
        return "{ const uint32_t ea = %s; %s %s = ea; }" % (ea, body(), R(f["ra"])) if update else body()

    @staticmethod
    def _spr_read(n):
        if n == 1: return "(c.so << 31) | (c.ov << 30) | (c.ca << 29) | c.string_bytes"
        if n == 8: return "c.lr"
        if n == 9: return "c.ctr"
        if 896 <= n <= 903 or 912 <= n <= 919: return "c.gqr[%d]" % (n & 7)   # 896 up: the same registers for games
        return "ppc::spr_read(c, %d)" % n

    @staticmethod
    def _spr_write(n, v):
        if n == 1: return "c.so = %s >> 31; c.ov = (%s >> 30) & 1; c.ca = (%s >> 29) & 1; c.string_bytes = %s & 127;" % (v, v, v, v)
        if n == 8: return "c.lr = %s;" % v
        if n == 9: return "c.ctr = %s;" % v
        if 896 <= n <= 903 or 912 <= n <= 919: return "c.gqr[%d] = %s;" % (n & 7, v)
        return "ppc::spr_write(c, %d, %s);" % (n, v)

    # ---- floating point ----
    def _float(self, op, f):
        d, a, b, k = f["fd"], f["fa"], f["fb"], f["fc"]
        D0, D1, A0, A1, B0, B1, C0, C1 = F0(d), F1(d), F0(a), F1(a), F0(b), F1(b), F0(k), F1(k)
        both = lambda x: "%s = %s = %s;" % (D0, D1, x)
        single = lambda x: both("ppc::fs(c, %s)" % x)
        double = lambda x: "%s = ppc::fd(c, %s);" % (D0, x)
        def product(left, factor):
            rhs = factor if k in self.wide else "ppc::f25(%s)" % factor
            return "ppc::mul(%s, %s)" % (left, rhs)

        def mac(fn, one):
            if one and k in self.wide:
                self.uses_wide_mac = True
                return "wide_mac<true>" if fn == "ppc::msub" else "wide_mac<false>"
            return fn + ("s" if one else "")

        arith = {"fadd": (A0, B0), "fsub": (A0, B0), "fmul": (A0, C0), "fdiv": (A0, B0)}
        if op in arith:
            return double("ppc::%s(%s, %s)" % ((op[1:],) + arith[op]))
        if op in ("fadds", "fsubs", "fdivs"):
            return single("ppc::%s(%s, %s)" % (op[1:4], A0, B0))
        if op == "fmuls":
            return single(product(A0, C0))
        if op[0] == "f" and op.rstrip("s")[1:] in MADD:
            one = op.endswith("s")
            fn, neg = MADD[op.rstrip("s")[1:]]
            x = "%s(%s, %s, %s)" % (mac(fn, one), A0, C0, B0)
            x = "ppc::%s(c, %s)" % ("fs" if one else "fd", x)
            x = "%s(%s)" % (neg, x) if neg else x
            return both(x) if one else "%s = %s;" % (D0, x)
        if op == "fres": return both("ppc::fres(%s)" % B0)
        if op == "frsqrte": return "%s = ppc::frsqrte(%s);" % (D0, B0)
        if op == "frsp": return single(B0)
        if op == "fmr": return "%s = %s;" % (U0(d), U0(b))
        if op == "fneg": return "%s = %s ^ 0x8000000000000000ull;" % (U0(d), U0(b))
        if op == "fabs": return "%s = %s & 0x7FFFFFFFFFFFFFFFull;" % (U0(d), U0(b))
        if op == "fnabs": return "%s = %s | 0x8000000000000000ull;" % (U0(d), U0(b))
        if op == "fsel": return "%s = %s >= 0.0 ? %s : %s;" % (U0(d), A0, U0(k), U0(b))
        if op in ("fcmpu", "fcmpo", "ps_cmpu0", "ps_cmpo0"): return "ppc::fcmp(c, %d, %s, %s);" % (f["crfd"], A0, B0)
        if op in ("ps_cmpu1", "ps_cmpo1"): return "ppc::fcmp(c, %d, %s, %s);" % (f["crfd"], A1, B1)
        if op == "fctiw": return "%s = ppc::fctiw(%s, false);" % (U0(d), B0)
        if op == "fctiwz": return "%s = ppc::fctiw(%s, true);" % (U0(d), B0)
        if op == "mffs": return "%s = 0xFFF8000000000000ull | c.fpscr;" % U0(d)
        if op == "mtfsf":
            m = sum(0xF << (28 - 4 * n) for n in range(8) if f["fm"] & (0x80 >> n))
            return "ppc::set_fpscr(c, (c.fpscr & %s) | ((uint32_t)%s & %s));" % (hexs(~m), U0(b), hexs(m))
        if op == "mtfsb0": return "ppc::set_fpscr(c, c.fpscr & ~%s);" % hexs(0x80000000 >> f["crbd"])
        if op == "mtfsb1": return "ppc::set_fpscr(c, c.fpscr | %s);" % hexs(0x80000000 >> f["crbd"])
        if op == "mtfsfi":
            sh = 28 - 4 * f["crfd"]
            return "ppc::set_fpscr(c, (c.fpscr & ~%s) | %s);" % (hexs(0xF << sh), hexs(f["imm"] << sh))
        if op == "mcrfs": return "c.cr[%d] = (uint8_t)((c.fpscr >> %d) & 15);" % (f["crfd"], 28 - 4 * f["crfs"])

        # paired singles: both halves are computed before either is written
        pair = lambda x, y: "{ const double x = %s, y = %s; %s = x; %s = y; }" % (x, y, D0, D1)
        singles = lambda x, y: pair("ppc::fs(c, %s)" % x, "ppc::fs(c, %s)" % y)
        moved = lambda x, y: "{ const uint64_t x = %s, y = %s; %s = x; %s = y; }" % (x, y, U0(d), U1(d))
        kind = op[3:]
        if kind in ("add", "sub", "div"):
            return singles("ppc::%s(%s, %s)" % (kind, A0, B0), "ppc::%s(%s, %s)" % (kind, A1, B1))
        if kind in ("mul", "muls0", "muls1"):
            c0, c1 = (C0, C1) if kind == "mul" else (C0, C0) if kind == "muls0" else (C1, C1)
            return singles(product(A0, c0), product(A1, c1))
        if kind in MADD or kind in ("madds0", "madds1"):
            c0, c1 = (C0, C1) if kind in MADD else (C0, C0) if kind == "madds0" else (C1, C1)
            fn, neg = MADD.get(kind, MADD["madd"])
            helper = mac(fn, True)
            x, y = ("ppc::fs(c, %s(%s, %s, %s))" % ((helper,) + t) for t in ((A0, c0, B0), (A1, c1, B1)))
            return pair("%s(%s)" % (neg, x) if neg else x, "%s(%s)" % (neg, y) if neg else y)
        if kind == "sum0": return singles("ppc::add(%s, %s)" % (A0, B1), C1)
        if kind == "sum1": return singles(C0, "ppc::add(%s, %s)" % (A0, B1))
        if kind == "res": return pair("ppc::fres(%s)" % B0, "ppc::fres(%s)" % B1)
        if kind == "rsqrte": return singles("ppc::frsqrte(%s)" % B0, "ppc::frsqrte(%s)" % B1)
        if kind == "sel":
            return moved("%s >= 0.0 ? %s : %s" % (A0, U0(k), U0(b)), "%s >= 0.0 ? %s : %s" % (A1, U1(k), U1(b)))
        if kind == "mr": return moved(U0(b), U1(b))
        if kind == "neg": return moved(*("%s ^ 0x8000000000000000ull" % u for u in (U0(b), U1(b))))
        if kind == "abs": return moved(*("%s & 0x7FFFFFFFFFFFFFFFull" % u for u in (U0(b), U1(b))))
        if kind == "nabs": return moved(*("%s | 0x8000000000000000ull" % u for u in (U0(b), U1(b))))
        if kind.startswith("merge"):
            return moved((U0, U1)[int(kind[5])](a), (U0, U1)[int(kind[6])](b))
        raise Unsupported(op)
