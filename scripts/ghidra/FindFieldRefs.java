// Find every instruction that touches [reg + <offset>], for given offsets.
//
// WHY. Darkest::ParseArguments stores the -firstroombattle data into the Darkest
// singleton:
//
//     *(char *)(darkest + 0x8b)  = have_firstroombattle
//      darkest + 0x8d/0x9d/0xad/0xbd = up to four monster NAMES
//     *(char *)(darkest + 0x1ce) = "the first room is special"
//
// Those fields are the whole encounter description, and the mod already holds a
// pointer to that object. What is missing is the code that READS them -- the
// path that turns "first room is special" into an actual battle. Find that and
// the guest can be dropped into the host's fight on demand, with no save, no
// campaign and no menu.
//
// A string anchor cannot find it: the flag is stored once and read elsewhere, so
// there is no literal to look for. Structure offsets are the only handle, which
// is what this scans for.
//
//   -postScript FindFieldRefs.java 0x1ce 0x8b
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
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.Instruction;
import ghidra.program.model.listing.InstructionIterator;

public class FindFieldRefs extends GhidraScript {

    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        if (args.length == 0) {
            println("usage: FindFieldRefs.java 0x1ce [0x8b ...]");
            return;
        }

        // Match the operand text Ghidra prints, e.g. "byte ptr [RCX + 0x1ce]".
        List<String> needles = new ArrayList<>();
        for (String a : args) {
            String hex = a.toLowerCase().startsWith("0x") ? a.substring(2) : a;
            needles.add("+ 0x" + hex.toLowerCase() + "]");
        }

        long base = currentProgram.getImageBase().getOffset();
        // function -> the offsets it touches, so a function using SEVERAL of
        // them stands out from one that happens to use a common offset.
        Map<String, Map<String, Integer>> hits = new LinkedHashMap<>();
        Map<String, Address> entry = new LinkedHashMap<>();

        InstructionIterator it = currentProgram.getListing().getInstructions(true);
        long scanned = 0;
        while (it.hasNext() && !monitor.isCancelled()) {
            Instruction ins = it.next();
            ++scanned;
            if ((scanned % 2000000) == 0) println("  scanned " + scanned + " instructions");
            String txt = ins.toString().toLowerCase();
            for (int i = 0; i < needles.size(); ++i) {
                if (!txt.contains(needles.get(i))) continue;
                Function f = getFunctionContaining(ins.getAddress());
                String name = (f != null) ? f.getName() : ("<none>@" + ins.getAddress());
                if (f != null) entry.putIfAbsent(name, f.getEntryPoint());
                hits.computeIfAbsent(name, k -> new LinkedHashMap<>())
                    .merge(args[i], 1, Integer::sum);
            }
        }

        List<String> out = new ArrayList<>();
        out.add("scanned " + scanned + " instructions");
        out.add("");
        // Functions touching the MOST distinct offsets first: the consumer of a
        // multi-field record touches several of them, a coincidence touches one.
        hits.entrySet().stream()
            .sorted((a, b) -> Integer.compare(b.getValue().size(), a.getValue().size()))
            .limit(60)
            .forEach(e -> {
                Address ep = entry.get(e.getKey());
                String rva = (ep != null)
                        ? String.format("rva 0x%X", ep.getOffset() - base) : "-";
                out.add(String.format("%-12s %-3d distinct  %s  %s",
                        rva, e.getValue().size(), e.getValue().toString(), e.getKey()));
            });

        File f = new File("C:/Games/steamapps/common/DarkestDungeon/_CoopModDev"
                + "/research/decomp/field_refs.txt");
        f.getParentFile().mkdirs();
        try (PrintWriter pw = new PrintWriter(f)) { for (String s : out) pw.println(s); }
        println("wrote " + f);
    }
}
