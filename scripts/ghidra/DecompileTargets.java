// Decompile functions by NAME or by STRING ANCHOR.
//
// Addresses move between game builds, so naming targets by address (as
// DecompileAt.java did) does not survive a patch. Two stable handles do:
//
//   1. A function name, once HarvestLambdaNames.java has renamed things
//      (dd_Battle__UpdateControl, dd_Darkest__EnableMultiplayer, ...).
//   2. A string literal the function references. Darkest.exe keeps its log
//      format strings, so "Darkest::ConnectionInitProcessor::PlayFabInit..."
//      is a direct anchor into the function that logs it -- which is how we
//      reach functions that lambda RTTI never named.
//
// Usage:
//   -postScript DecompileTargets.java name:UpdateControl @"ENET: server start"
//
//   name:<substring>   decompile every function whose name contains <substring>
//   @<text>            decompile every function referencing a string containing <text>
//
// Output: one file per target under research/decomp/.
//
//@category DarkestDungeon

import java.io.File;
import java.io.PrintWriter;
import java.util.ArrayList;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;

import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileResults;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.data.StringDataInstance;
import ghidra.program.model.listing.Data;
import ghidra.program.model.listing.DataIterator;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.FunctionIterator;
import ghidra.program.model.symbol.Reference;

public class DecompileTargets extends GhidraScript {

    private static final String OUT_DIR =
        "C:\\Games\\steamapps\\common\\DarkestDungeon\\_CoopModDev\\research\\decomp";

    private static final int MAX_PER_TARGET = 6;

    private String sanitize(String s) {
        return s.replaceAll("[^A-Za-z0-9_.-]", "_");
    }

    private List<Function> byName(String needle) {
        List<Function> hits = new ArrayList<>();
        FunctionIterator it = currentProgram.getFunctionManager().getFunctions(true);
        while (it.hasNext() && !monitor.isCancelled()) {
            Function f = it.next();
            if (f.getName().toLowerCase().contains(needle.toLowerCase())) {
                hits.add(f);
            }
        }
        return hits;
    }

    private List<Function> byString(String needle) {
        Set<Function> hits = new LinkedHashSet<>();
        DataIterator it = currentProgram.getListing().getDefinedData(true);
        while (it.hasNext() && !monitor.isCancelled()) {
            Data d = it.next();
            StringDataInstance sdi = StringDataInstance.getStringDataInstance(d);
            if (sdi == StringDataInstance.NULL_INSTANCE) {
                continue;
            }
            String v = sdi.getStringValue();
            if (v == null || !v.contains(needle)) {
                continue;
            }
            Address a = d.getAddress();
            println("  string @" + a + " : " + (v.length() > 80 ? v.substring(0, 80) : v));
            Reference[] refs = getReferencesTo(a);
            if (refs == null) {
                continue;
            }
            for (Reference r : refs) {
                Function f = getFunctionContaining(r.getFromAddress());
                if (f != null) {
                    hits.add(f);
                }
            }
        }
        return new ArrayList<>(hits);
    }

    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        if (args.length == 0) {
            println("usage: DecompileTargets.java name:<substr> | @<string>");
            return;
        }

        new File(OUT_DIR).mkdirs();
        DecompInterface decomp = new DecompInterface();
        decomp.openProgram(currentProgram);

        try {
            for (String arg : args) {
                boolean isString = arg.startsWith("@");
                String needle = isString ? arg.substring(1) : arg.replaceFirst("^name:", "");
                println("=== target: " + arg + " ===");

                List<Function> hits = isString ? byString(needle) : byName(needle);
                if (hits.isEmpty()) {
                    println("  no match");
                    continue;
                }
                println("  " + hits.size() + " function(s)");

                File out = new File(OUT_DIR, sanitize(arg) + ".c");
                try (PrintWriter pw = new PrintWriter(out)) {
                    pw.println("// target: " + arg);
                    pw.println("// matches: " + hits.size());
                    pw.println();
                    int n = 0;
                    for (Function f : hits) {
                        if (++n > MAX_PER_TARGET) {
                            pw.println("// ... " + (hits.size() - MAX_PER_TARGET) + " more omitted");
                            break;
                        }
                        pw.println("// ===== " + f.getName() + " @ " + f.getEntryPoint()
                                   + "  (" + f.getBody().getNumAddresses() + " bytes) =====");
                        DecompileResults res = decomp.decompileFunction(f, 300, monitor);
                        if (res == null || !res.decompileCompleted()) {
                            pw.println("// decompile failed: "
                                       + (res != null ? res.getErrorMessage() : "no result"));
                            continue;
                        }
                        pw.println(res.getDecompiledFunction().getC());
                        pw.println();
                        println("    " + f.getName() + " @ " + f.getEntryPoint());
                    }
                }
                println("  wrote " + out);
            }
        } finally {
            decomp.dispose();
        }
    }
}
