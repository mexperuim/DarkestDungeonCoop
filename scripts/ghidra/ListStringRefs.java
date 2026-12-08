// For each function matching a name substring, list the string literals it
// references.
//
// This is the companion to DDCoop's string-anchor resolver: to hook a function
// at runtime without hardcoding an address, we need a string that is referenced
// from inside it and ideally nowhere else. This finds the candidates, and
// reports how many functions reference each one so uniqueness is visible.
//
// Usage:
//   -postScript ListStringRefs.java UpdateLogicInternal EnableMultiplayer
//
//@category DarkestDungeon

import java.io.File;
import java.io.PrintWriter;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.data.StringDataInstance;
import ghidra.program.model.listing.Data;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.FunctionIterator;
import ghidra.program.model.listing.Instruction;
import ghidra.program.model.listing.InstructionIterator;
import ghidra.program.model.symbol.Reference;

public class ListStringRefs extends GhidraScript {

    private static final String OUT =
        "C:\\Games\\steamapps\\common\\DarkestDungeon\\_CoopModDev\\research\\string_anchors.txt";

    private String stringAt(Address a) {
        Data d = getDataAt(a);
        if (d == null) {
            return null;
        }
        StringDataInstance sdi = StringDataInstance.getStringDataInstance(d);
        if (sdi == StringDataInstance.NULL_INSTANCE) {
            return null;
        }
        return sdi.getStringValue();
    }

    /** How many distinct functions reference this address? 1 == a unique anchor. */
    private int refFunctionCount(Address a) {
        List<Address> seen = new ArrayList<>();
        Reference[] refs = getReferencesTo(a);
        if (refs == null) {
            return 0;
        }
        for (Reference r : refs) {
            Function f = getFunctionContaining(r.getFromAddress());
            if (f != null && !seen.contains(f.getEntryPoint())) {
                seen.add(f.getEntryPoint());
            }
        }
        return seen.size();
    }

    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        if (args.length == 0) {
            println("usage: ListStringRefs.java <name substring> [...]");
            return;
        }

        List<String> out = new ArrayList<>();
        for (String needle : args) {
            out.add("================ " + needle + " ================");
            println("=== " + needle + " ===");

            FunctionIterator it = currentProgram.getFunctionManager().getFunctions(true);
            while (it.hasNext() && !monitor.isCancelled()) {
                Function f = it.next();
                if (!f.getName().toLowerCase().contains(needle.toLowerCase())) {
                    continue;
                }
                String head = f.getName() + " @ " + f.getEntryPoint()
                              + " (" + f.getBody().getNumAddresses() + " bytes)";
                out.add(head);
                println("  " + head);

                Map<String, Integer> found = new LinkedHashMap<>();
                InstructionIterator ii =
                    currentProgram.getListing().getInstructions(f.getBody(), true);
                while (ii.hasNext()) {
                    Instruction ins = ii.next();
                    for (Reference r : ins.getReferencesFrom()) {
                        String s = stringAt(r.getToAddress());
                        if (s == null || s.length() < 6) {
                            continue;
                        }
                        found.putIfAbsent(s, refFunctionCount(r.getToAddress()));
                    }
                }
                if (found.isEmpty()) {
                    out.add("    (no string references)");
                }
                for (Map.Entry<String, String> ignored : new LinkedHashMap<String, String>().entrySet()) {
                    // no-op, keeps generics happy across Ghidra versions
                }
                for (Map.Entry<String, Integer> e : found.entrySet()) {
                    String tag = e.getValue() == 1 ? "UNIQUE" : ("shared x" + e.getValue());
                    String line = String.format("    [%-10s] %s", tag,
                        e.getKey().replace("\n", "\\n").replace("\r", "\\r"));
                    out.add(line);
                    println(line);
                }
                out.add("");
            }
        }

        File f = new File(OUT);
        f.getParentFile().mkdirs();
        try (PrintWriter pw = new PrintWriter(f)) {
            for (String s : out) {
                pw.println(s);
            }
        }
        println("wrote " + OUT);
    }
}
