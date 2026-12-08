// Dump instructions in an address range. Confirmation tool: a call site chosen
// from a decompile is a guess until the surrounding machine code agrees.
//
//   -postScript DisasmRange.java 140759b40 140759d95
//
//@category DarkestDungeon

import java.io.File;
import java.io.PrintWriter;
import java.util.ArrayList;
import java.util.List;

import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Instruction;
import ghidra.program.model.listing.Listing;

public class DisasmRange extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        if (args.length < 2) { println("usage: DisasmRange.java <start> <end>"); return; }
        Address start = toAddr(args[0]);
        Address end = toAddr(args[1]);
        long base = currentProgram.getImageBase().getOffset();
        Listing listing = currentProgram.getListing();

        List<String> out = new ArrayList<>();
        Instruction ins = listing.getInstructionAt(start);
        if (ins == null) ins = listing.getInstructionAfter(start);
        while (ins != null && ins.getAddress().compareTo(end) <= 0) {
            out.add(String.format("%s  rva %-8s  %s", ins.getAddress(),
                    Long.toHexString(ins.getAddress().getOffset() - base).toUpperCase(),
                    ins.toString()));
            ins = listing.getInstructionAfter(ins.getAddress());
        }
        File f = new File("C:/Games/steamapps/common/DarkestDungeon/_CoopModDev"
                + "/research/decomp/disasm_" + args[0] + ".txt");
        f.getParentFile().mkdirs();
        try (PrintWriter pw = new PrintWriter(f)) { for (String s : out) pw.println(s); }
        println("wrote " + f + " (" + out.size() + " instructions)");
    }
}
