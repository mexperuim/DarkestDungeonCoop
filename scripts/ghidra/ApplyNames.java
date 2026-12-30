// Write what we have learned into the analysed project: names and notes.
//
// WHY (2026-12-29, user: "a ghidra project that, when it decompiles or learns
// something is added to a project it can reference later"). Until now findings
// lived only in notes and in the mod's source; the project itself
// stayed anonymous (FUN_1407...), and each new build started from nothing.
// Every address the mod uses, and every function worth finding again, goes in a
// names file (research\ghidra\names_<build>.tsv), and this puts them in the
// project, so decompiles read "RaidDisplay_Bark(...)" instead of FUN_140770cf0.
//
// Usage:
//   .\Run-GhidraScript.ps1 ApplyNames.java -ProjectName DD1_6AE4C882 -Args '<names.tsv>'
//
// names.tsv: one line per address, tab-separated:
//   <rva hex>  <name>  <note>
// rva is relative to the image base (0x140000000), as dd_offsets.h writes it.
// A line starting with # is a comment. A function starting at the address is
// renamed (one is created if the analysis found code but no function); anything
// else gets a label. The note becomes the address's plate comment.
// Safe to run again: names are replaced, notes rewritten.
//
//@category DarkestDungeon
import java.io.BufferedReader;
import java.io.FileReader;

import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.CodeUnit;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.Instruction;
import ghidra.program.model.symbol.SourceType;
import ghidra.program.model.symbol.Symbol;

public class ApplyNames extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        if (args.length < 1) {
            println("usage: ApplyNames.java <names.tsv>");
            return;
        }
        long base = currentProgram.getImageBase().getOffset();
        int named = 0, labelled = 0, skipped = 0;
        try (BufferedReader r = new BufferedReader(new FileReader(args[0]))) {
            String line;
            while ((line = r.readLine()) != null) {
                line = line.trim();
                if (line.isEmpty() || line.startsWith("#")) continue;
                String[] f = line.split("\t");
                if (f.length < 2) { skipped++; continue; }
                long rva;
                try {
                    rva = Long.parseLong(f[0].trim().replaceFirst("^0[xX]", ""), 16);
                } catch (NumberFormatException e) {
                    skipped++;
                    continue;
                }
                String name = f[1].trim().replaceAll("[^A-Za-z0-9_:]", "_");
                String note = f.length > 2 ? f[2].trim() : "";
                Address a = toAddr(base + rva);
                Function fn = getFunctionAt(a);
                Instruction ins = getInstructionAt(a);
                if (fn == null && ins != null && getFunctionContaining(a) == null) {
                    fn = createFunction(a, null);
                }
                if (fn != null && fn.getEntryPoint().equals(a)) {
                    fn.setName(name, SourceType.USER_DEFINED);
                    named++;
                } else {
                    Symbol s = getSymbolAt(a);
                    if (s != null && s.getSource() == SourceType.USER_DEFINED) s.delete();
                    createLabel(a, name, true, SourceType.USER_DEFINED);
                    labelled++;
                }
                if (!note.isEmpty()) {
                    currentProgram.getListing().setComment(a, CodeUnit.PLATE_COMMENT,
                                                           name + ": " + note);
                }
            }
        }
        println("renamed " + named + " function(s), labelled " + labelled +
                " address(es), skipped " + skipped + " line(s)");
    }
}
