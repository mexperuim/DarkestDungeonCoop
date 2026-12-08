// For each address given, name the functions that reference it.
//
// WHY THIS EXISTS. Function addresses taken from a leaked symbol list are for a
// DIFFERENT build: Party::OnRaidStart was listed at 1405efaa0, and in THIS
// binary that offset lands on data (F0 03 00 00 BA 09 ...), while
// Hero::OnRaidStart at 1405bbb50 lands mid-instruction. Hooking either would
// corrupt the process, so a leaked address is a hint and never a target.
//
// What IS reliable here is RTTI. A lambda declared inside a function gets its
// own _Func_impl_no_alloc vtable whose demangled name carries the enclosing
// function -- for example
//
//   ...QEAAX_NPEBURaidStartParameters::Party::?1??OnRaidStart::V<lambda_6>
//
// and the std::function that wraps it is CONSTRUCTED inside that enclosing
// function. So the code referencing the vtable is the function itself. That
// turns "where is Party::OnRaidStart in this build" into "who points at
// 0xE97B00", which is a question the program database can answer exactly.
//
// Usage (addresses are absolute, as Ghidra shows them):
//   -postScript FindXrefs.java 140E97B00 140E97AC0
//
//@category DarkestDungeon

import java.io.File;
import java.io.PrintWriter;

import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.symbol.Reference;
import ghidra.program.model.symbol.ReferenceIterator;

public class FindXrefs extends GhidraScript {

    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        if (args.length == 0) {
            println("FindXrefs: no addresses given");
            return;
        }

        File out = new File("C:/Games/steamapps/common/DarkestDungeon/"
                            + "_CoopModDev/research/xrefs.txt");
        PrintWriter w = new PrintWriter(out, "UTF-8");

        for (String a : args) {
            String clean = a.trim().replace("0x", "").replace("0X", "");
            Address addr;
            try {
                addr = currentProgram.getAddressFactory().getAddress(clean);
            } catch (Exception e) {
                emit(w, "=== " + a + " === BAD ADDRESS");
                continue;
            }
            if (addr == null) {
                emit(w, "=== " + a + " === BAD ADDRESS");
                continue;
            }

            emit(w, "================ " + addr + " ================");
            ReferenceIterator it = currentProgram.getReferenceManager().getReferencesTo(addr);
            int n = 0;
            while (it.hasNext()) {
                Reference r = it.next();
                Address from = r.getFromAddress();
                Function f = getFunctionContaining(from);
                // The containing function is the answer; the reference site is
                // printed too, because a vtable referenced from several places
                // needs the sites compared rather than the first one trusted.
                String owner = (f == null)
                    ? "<no function>"
                    : f.getName() + " @ " + f.getEntryPoint()
                        + " (size " + f.getBody().getNumAddresses() + ")";
                emit(w, String.format("  from %s  %-14s  %s", from, r.getReferenceType(), owner));
                ++n;
            }
            if (n == 0) {
                emit(w, "  (nothing references it -- the address may be data Ghidra "
                        + "never disassembled, or the reference is computed)");
            }
            emit(w, "");
        }

        w.close();
        println("wrote " + out.getAbsolutePath());
    }

    private void emit(PrintWriter w, String s) {
        println(s);
        w.println(s);
    }
}
