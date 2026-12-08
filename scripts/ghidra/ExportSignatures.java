// Describe addresses in THIS build well enough to find them again in another.
//
// A game update moves nearly every function and global. Names from a leaked
// symbol list are not trustworthy (another build), but the code itself mostly
// is: a function's instructions with their operands masked out -- no call
// targets, no RIP-relative displacements, no immediates -- are the same bytes in
// the next build unless the function itself was edited.
//
// For each RVA (hex, one per line in the input file) this writes one line:
//
//   code, function entry:   RVA entry  <fnEntryRva> <nInst> 0      <sig>
//   code, inside function:  RVA inside <fnEntryRva> <nInst> <idx>  <sig>
//   data with code refs:    RVA data   <fnEntryRva> <nInst> <idx>  <sig> op=<n> delta=<d>
//   nothing usable:         RVA none   ...
//
// <sig> is the masked instruction bytes of the whole function (hex, '.' between
// instructions, at most 400 instructions). For data, up to three referencing
// instructions are written (one line each); "delta" is how far the RVA lies past
// the nearest referenced address when the RVA itself is never referenced
// (a field inside a global struct).
//
// Usage: -postScript ExportSignatures.java <in.txt> <out.txt>
//
//@category DarkestDungeon

import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.io.PrintWriter;
import java.util.ArrayList;
import java.util.List;

import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.Instruction;
import ghidra.program.model.listing.InstructionIterator;
import ghidra.program.model.mem.MemoryBlock;
import ghidra.program.model.symbol.Reference;

public class ExportSignatures extends GhidraScript {

    // Whole functions: a return address deep inside a 3,000-instruction function
    // (0x759B54) came back "index -1" when this was 400.
    static final int MAX_INST = 6000;

    static String maskedHex(Instruction inst) throws Exception {
        byte[] b = inst.getBytes();
        byte[] m = inst.getPrototype().getInstructionMask().getBytes();
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < b.length; ++i) {
            int mb = i < m.length ? (m[i] & 0xFF) : 0;
            sb.append(String.format("%02x", (b[i] & mb) & 0xFF));
        }
        return sb.toString();
    }

    List<Instruction> body(Function f) {
        List<Instruction> out = new ArrayList<>();
        InstructionIterator it = currentProgram.getListing().getInstructions(f.getBody(), true);
        while (it.hasNext() && out.size() < MAX_INST) out.add(it.next());
        return out;
    }

    String sig(List<Instruction> insts) throws Exception {
        StringBuilder sb = new StringBuilder();
        for (Instruction i : insts) {
            if (sb.length() > 0) sb.append('.');
            sb.append(maskedHex(i));
        }
        return sb.toString();
    }

    int indexOf(List<Instruction> insts, Address a) {
        for (int k = 0; k < insts.size(); ++k) if (insts.get(k).contains(a)) return k;
        return -1;
    }

    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        if (args.length < 2) { println("usage: ExportSignatures.java <in> <out>"); return; }
        long base = currentProgram.getImageBase().getOffset();
        PrintWriter w = new PrintWriter(new File(args[1]), "UTF-8");
        BufferedReader r = new BufferedReader(new FileReader(args[0]));
        String line;
        while ((line = r.readLine()) != null) {
            line = line.trim();
            if (line.isEmpty()) continue;
            long rva = Long.parseLong(line.replace("0x", ""), 16);
            Address a = toAddr(base + rva);
            MemoryBlock blk = getMemoryBlock(a);
            String tag = String.format("%X", rva);
            if (blk == null) { w.println(tag + " none noblock"); continue; }
            if (blk.isExecute()) {
                Function f = getFunctionContaining(a);
                if (f == null) { w.println(tag + " none nofunc"); continue; }
                List<Instruction> insts = body(f);
                boolean entry = f.getEntryPoint().equals(a);
                int idx = entry ? 0 : indexOf(insts, a);
                long inOff = entry ? 0 : (idx >= 0 ? a.subtract(insts.get(idx).getAddress()) : 0);
                w.println(tag + " " + (entry ? "entry" : "inside") + " "
                          + String.format("%X", f.getEntryPoint().getOffset() - base) + " "
                          + insts.size() + " " + idx + " " + sig(insts) + " inoff=" + inOff);
                continue;
            }
            // Data: the referencing instructions carry the new address. When the RVA
            // itself is never referenced, walk back to the nearest address that is.
            int written = 0;
            for (int delta = 0; delta <= 0x200 && written == 0; ++delta) {
                Address probe = a.subtract(delta);
                Reference[] refs = getReferencesTo(probe);
                for (Reference ref : refs) {
                    if (written >= 3) break;
                    Address from = ref.getFromAddress();
                    Function f = getFunctionContaining(from);
                    if (f == null) continue;
                    List<Instruction> insts = body(f);
                    int idx = indexOf(insts, from);
                    if (idx < 0) continue;
                    w.println(tag + " data " + String.format("%X", f.getEntryPoint().getOffset() - base)
                              + " " + insts.size() + " " + idx + " " + sig(insts)
                              + " op=" + ref.getOperandIndex() + " delta=" + delta);
                    ++written;
                }
            }
            if (written == 0) w.println(tag + " none norefs block=" + blk.getName());
        }
        r.close();
        w.close();
        println("wrote " + args[1]);
    }
}
