// Find the ONE slot-4 ("who controls me?") call the battle state machine makes
// in its skill-selection case.
//
// WHY THIS IS NEEDED. Swapping Monster::slot4 to return the actor makes a
// monster claim player control everywhere, and slot 4 is asked 19 times in the
// state machine alone plus more outside it -- one of those runs hero-only quirk
// and buff bookkeeping, which has no container on a monster and crashed reading
// address 0. Only one call site should change behaviour: the one whose result
// decides between "ask the AI now" and "wait for a parked skill".
//
// So: find every reference to Battle::GetMonsterAISelectSkill, and for each,
// walk backwards through the instruction stream printing the CALL [reg+0x20]
// sites that precede it. The nearest one is the controller question for that
// case, and its RETURN address (the instruction after it) is what a detour can
// compare against exactly -- no window, no heuristic.
//
//   -postScript FindControllerCall.java 14059d620 [14059e290]
//
//@category DarkestDungeon

import java.io.File;
import java.io.PrintWriter;
import java.util.ArrayList;
import java.util.List;

import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.Instruction;
import ghidra.program.model.listing.Listing;
import ghidra.program.model.symbol.Reference;
import ghidra.program.model.symbol.ReferenceIterator;

public class FindControllerCall extends GhidraScript {

    private static final int kMaxBack = 4000;   // instructions to walk back
    private static final int kReport  = 4;      // candidates to print per site

    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        if (args.length == 0) {
            println("usage: FindControllerCall.java <target-func-addr> [...]");
            return;
        }

        List<String> out = new ArrayList<>();
        Listing listing = currentProgram.getListing();
        long base = currentProgram.getImageBase().getOffset();

        for (String a : args) {
            Address target = toAddr(a);
            Function tf = getFunctionAt(target);
            String hdr = "================ callers of " + a + "  ("
                    + (tf != null ? tf.getName() : "?") + ") ================";
            out.add(hdr);
            println(hdr);

            ReferenceIterator refs =
                    currentProgram.getReferenceManager().getReferencesTo(target);
            while (refs.hasNext()) {
                Reference r = refs.next();
                Address from = r.getFromAddress();
                Function cf = getFunctionContaining(from);
                out.add("");
                out.add("call site " + from + "  rva 0x"
                        + Long.toHexString(from.getOffset() - base).toUpperCase()
                        + "  in " + (cf != null ? cf.getName() : "<no function>"));

                // Walk back through instructions looking for CALL [reg+0x20].
                Instruction ins = listing.getInstructionBefore(from);
                int seen = 0;
                for (int i = 0; i < kMaxBack && ins != null && seen < kReport; ++i) {
                    if (cf != null && !cf.getBody().contains(ins.getAddress())) break;
                    String m = ins.getMnemonicString();
                    if (m.equalsIgnoreCase("CALL")) {
                        String txt = ins.toString();
                        // Indirect through a vtable: CALL qword ptr [RAX + 0x20]
                        if (txt.contains("0x20]") || txt.contains("+ 0x20")) {
                            Address after = ins.getAddress().add(ins.getLength());
                            out.add("   candidate  call at " + ins.getAddress()
                                    + "  rva 0x" + Long.toHexString(
                                            ins.getAddress().getOffset() - base).toUpperCase()
                                    + "   [" + txt + "]");
                            out.add("      RETURN ADDRESS (what _ReturnAddress() sees) = "
                                    + after + "  rva 0x" + Long.toHexString(
                                            after.getOffset() - base).toUpperCase());
                            ++seen;
                        }
                    }
                    ins = listing.getInstructionBefore(ins.getAddress());
                }
                if (seen == 0) out.add("   no CALL [reg+0x20] found before this site");
            }
            out.add("");
        }

        File f = new File("C:\\Games\\steamapps\\common\\DarkestDungeon\\_CoopModDev"
                + "\\research\\decomp\\controller_call_sites.txt");
        f.getParentFile().mkdirs();
        try (PrintWriter pw = new PrintWriter(f)) {
            for (String s : out) pw.println(s);
        }
        println("wrote " + f);
    }
}
