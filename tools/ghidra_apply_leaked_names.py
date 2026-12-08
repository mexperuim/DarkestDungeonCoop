# Applies the function names that leak through lambda RTTI to a Ghidra program.
# @category DDCoop
#
# Run this INSIDE Ghidra (Script Manager, or headless -postScript), not from a
# shell. It needs the analysed program.
#
# WHY THIS WORKS
# Darkest.exe has no PDB, so Ghidra names nearly everything FUN_xxxxxxxx. But a
# lambda declared inside a function gets a mangled RTTI type name that embeds
# its *enclosing* function:
#
#   .?AV<lambda_1>@?1??Initialize@PlayFabAndSteamP2PManagement@PlayFabAndSteam@Network@@QEAAXXZ@
#             ^enclosing function ---^  ^--- its scopes ---^
#
# That gives us the name but not the address. The address comes from the other
# direction: the lambda's own vtable is referenced by the code that constructs
# it -- which is, by definition, inside the enclosing function. So:
#
#   lambda type descriptor -> complete object locator -> vtable
#     -> references to that vtable -> containing function -> rename it
#
# ~630 names are recoverable this way, and they are the interesting ones:
# Battle::ApplyHit, Darkest::EnableMultiplayer, Battle::UpdateControl, and the
# whole Network::MultiplayerAPI surface.

import re

from ghidra.program.model.symbol import SourceType

LAMBDA_RE = re.compile(
    r"\?\?"
    r"([A-Za-z_][A-Za-z0-9_]{1,60})@"
    r"((?:[A-Za-z_][A-Za-z0-9_?$<>]{0,60}@){0,6})"
    r"@"
)

prog = currentProgram  # noqa: F821  (injected by Ghidra)
mem = prog.getMemory()
base = prog.getImageBase().getOffset()
listing = prog.getListing()
fm = prog.getFunctionManager()
ref_mgr = prog.getReferenceManager()
af = prog.getAddressFactory().getDefaultAddressSpace()


def addr(offset):
    return af.getAddress(offset)


def read_u32(offset):
    try:
        return mem.getInt(addr(offset)) & 0xFFFFFFFF
    except Exception:
        return None


def read_u64(offset):
    try:
        return mem.getLong(addr(offset)) & 0xFFFFFFFFFFFFFFFF
    except Exception:
        return None


def read_cstr(offset, limit=512):
    out = bytearray()
    a = addr(offset)
    for _ in range(limit):
        try:
            b = mem.getByte(a) & 0xFF
        except Exception:
            return None
        if b == 0:
            break
        out.append(b)
        a = a.add(1)
    try:
        return out.decode("ascii")
    except Exception:
        return None


def demangle_scope(fn, scope_blob):
    scopes = [p for p in scope_blob.split("@") if p]
    return "::".join(list(reversed(scopes)) + [fn])


def blocks(names):
    out = []
    for b in mem.getBlocks():
        if b.getName() in names and b.isInitialized():
            out.append((b.getStart().getOffset(), b.getEnd().getOffset()))
    return out


print("[*] image base 0x%X" % base)

# --- 1. type descriptors whose names encode an enclosing function ------------
# TypeDescriptor { void* vfptr; void* spare; char name[]; }  -> name at +16
wanted = {}  # type descriptor RVA -> pretty name
data_blocks = blocks((".rdata", ".data"))
for lo, hi in data_blocks:
    off = lo
    while off < hi - 4:
        # cheap prefilter: look for the ".?AV" / ".?AU" signature
        v = read_u32(off)
        if v == 0x56413F2E or v == 0x55413F2E:  # ".?AV" / ".?AU" little-endian
            s = read_cstr(off)
            if s and "<lambda" in s:
                m = LAMBDA_RE.search(s)
                if m:
                    fn = m.group(1)
                    if not fn.startswith("lambda") and "$" not in fn:
                        wanted[off - 16 - base] = demangle_scope(fn, m.group(2))
            off += 4
        else:
            off += 4
print("[*] lambda type descriptors carrying a function name: %d" % len(wanted))

# --- 2. complete object locators -> vtables ---------------------------------
# x64 COL { u32 sig(=1); u32 offset; u32 cdOffset; u32 pTypeDescriptor;
#           u32 pClassDescriptor; u32 pSelf; }
vtable_names = {}  # vtable address -> pretty name
for lo, hi in data_blocks:
    off = lo
    while off < hi - 24:
        if read_u32(off) == 1:
            td_rva = read_u32(off + 12)
            self_rva = read_u32(off + 20)
            if td_rva in wanted and self_rva is not None and base + self_rva == off:
                col_addr = off
                # a vtable is preceded by a pointer to its COL
                for lo2, hi2 in data_blocks:
                    o2 = lo2
                    while o2 < hi2 - 8:
                        if read_u64(o2) == col_addr:
                            vtable_names[o2 + 8] = wanted[td_rva]
                            o2 += 8
                        o2 += 8
        off += 4
print("[*] lambda vtables located: %d" % len(vtable_names))

# --- 3. references to those vtables name their containing function ----------
renamed = 0
collisions = 0
skipped = 0
seen = {}

for vt_addr, pretty in vtable_names.items():
    a = addr(vt_addr)
    for ref in ref_mgr.getReferencesTo(a):
        src = ref.getFromAddress()
        f = fm.getFunctionContaining(src)
        if f is None:
            skipped += 1
            continue
        cur = f.getName()
        if not cur.startswith("FUN_") and not cur.startswith("SUB_"):
            # already named (by RTTI, a symbol, or a previous run) -- leave it
            continue
        entry = f.getEntryPoint()
        if entry in seen and seen[entry] != pretty:
            collisions += 1
            continue
        seen[entry] = pretty
        try:
            f.setName(pretty.replace("::", "__"), SourceType.USER_DEFINED)
            f.setComment("recovered from lambda RTTI: %s" % pretty)
            renamed += 1
        except Exception as e:
            print("    ! %s: %s" % (pretty, e))

print("")
print("[+] renamed %d functions" % renamed)
print("[*] %d vtable refs had no containing function (data refs)" % skipped)
print("[*] %d collisions (two names claiming one function) left alone" % collisions)
print("[*] names use '__' instead of '::' so Ghidra treats them as flat symbols")
