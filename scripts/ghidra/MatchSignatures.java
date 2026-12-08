// Find, in THIS build, the addresses ExportSignatures.java described in another.
//
// Every function here gets the same masked-instruction signature. An old
// function is matched when:
//   exact   -- identical full signature, and it is the only function that has it
//   prefix  -- no exact match; the first 24 instructions match exactly one function
//   fuzzy   -- neither; the unique best function by instruction-level similarity
//              (same instruction count +-15%, >= 85% instructions identical)
// Anything else is written as UNMATCHED rather than guessed.
//
// Output, one line per exported line:
//   <oldRva> <newRva> <kind> <confidence> <note>
//
// For data, the new address is read from the matched function's instruction at
// the same index (its reference on the same operand), plus the recorded delta.
//
// Usage: -postScript MatchSignatures.java <signatures.txt> <out.txt>
//
//@category DarkestDungeon

import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.io.PrintWriter;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.FunctionIterator;
import ghidra.program.model.listing.Instruction;
import ghidra.program.model.listing.InstructionIterator;
import ghidra.program.model.symbol.Reference;

public class MatchSignatures extends GhidraScript {

    static final int MAX_INST = 6000;
    static final int PREFIX = 24;
    static final int FUZZY_MAX = 1200;   // LCS is quadratic; bigger functions must match exactly or by prefix

    static class Fn {
        Function f;
        String[] inst;
        String full;
        String prefix;
    }

    List<Fn> all = new ArrayList<>();
    Map<String, List<Fn>> byFull = new HashMap<>();
    Map<String, List<Fn>> byPrefix = new HashMap<>();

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

    static String join(String[] parts, int n) {
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < n && i < parts.length; ++i) {
            if (i > 0) sb.append('.');
            sb.append(parts[i]);
        }
        return sb.toString();
    }

    void index() throws Exception {
        FunctionIterator it = currentProgram.getFunctionManager().getFunctions(true);
        int n = 0;
        while (it.hasNext()) {
            Function f = it.next();
            List<Instruction> insts = body(f);
            if (insts.isEmpty()) continue;
            Fn fn = new Fn();
            fn.f = f;
            fn.inst = new String[insts.size()];
            for (int i = 0; i < insts.size(); ++i) fn.inst[i] = maskedHex(insts.get(i));
            fn.full = join(fn.inst, fn.inst.length);
            fn.prefix = join(fn.inst, PREFIX);
            all.add(fn);
            byFull.computeIfAbsent(fn.full, k -> new ArrayList<>()).add(fn);
            if (fn.inst.length >= PREFIX) byPrefix.computeIfAbsent(fn.prefix, k -> new ArrayList<>()).add(fn);
            if (++n % 20000 == 0) println("indexed " + n + " functions");
        }
        println("indexed " + n + " functions");
    }

    // Longest-common-subsequence ratio on instruction strings, bounded.
    static double similarity(String[] a, String[] b) {
        int n = a.length, m = b.length;
        int[] prev = new int[m + 1], cur = new int[m + 1];
        for (int i = 1; i <= n; ++i) {
            for (int j = 1; j <= m; ++j) {
                cur[j] = a[i - 1].equals(b[j - 1]) ? prev[j - 1] + 1 : Math.max(prev[j], cur[j - 1]);
            }
            int[] t = prev; prev = cur; cur = t;
        }
        return (2.0 * prev[m]) / (n + m);
    }

    // Returns {fn, confidence}
    Object[] match(String sig, int nInst) {
        List<Fn> ex = byFull.get(sig);
        if (ex != null && ex.size() == 1) return new Object[]{ex.get(0), "exact"};
        if (ex != null && ex.size() > 1) {
            StringBuilder c = new StringBuilder();
            long base = currentProgram.getImageBase().getOffset();
            for (Fn fn : ex) c.append(String.format(" %X", fn.f.getEntryPoint().getOffset() - base));
            return new Object[]{null, "ambiguous-exact(" + ex.size() + "):" + c.toString().trim().replace(' ', ',')};
        }
        String[] parts = sig.split("\\.");
        if (parts.length >= PREFIX) {
            List<Fn> pr = byPrefix.get(join(parts, PREFIX));
            if (pr != null && pr.size() == 1) return new Object[]{pr.get(0), "prefix"};
        }
        Fn best = null;
        double bestScore = 0, second = 0;
        if (parts.length > FUZZY_MAX) {
            return new Object[]{null, "unmatched(too large for fuzzy, " + parts.length + " instructions)"};
        }
        for (Fn fn : all) {
            int len = fn.inst.length;
            if (len < parts.length * 0.85 || len > parts.length * 1.15) continue;
            if (!fn.inst[0].equals(parts[0])) continue;
            double s = similarity(parts, fn.inst);
            if (s > bestScore) { second = bestScore; bestScore = s; best = fn; }
            else if (s > second) second = s;
        }
        if (best != null && bestScore >= 0.85 && bestScore - second >= 0.05) {
            return new Object[]{best, String.format("fuzzy%.2f", bestScore)};
        }
        return new Object[]{null, String.format("unmatched(best %.2f second %.2f)", bestScore, second)};
    }

    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        if (args.length < 2) { println("usage: MatchSignatures.java <sigs> <out>"); return; }
        long base = currentProgram.getImageBase().getOffset();
        index();
        PrintWriter w = new PrintWriter(new File(args[1]), "UTF-8");
        BufferedReader r = new BufferedReader(new FileReader(args[0]));
        String line;
        while ((line = r.readLine()) != null) {
            String[] t = line.trim().split(" ");
            if (t.length < 2) continue;
            String old = t[0], kind = t[1];
            if (kind.equals("none")) { w.println(old + " ? none " + line.substring(line.indexOf("none") + 4).trim()); continue; }
            int nInst = Integer.parseInt(t[3]);
            int idx = Integer.parseInt(t[4]);
            String sig = t[5];
            Object[] m = match(sig, nInst);
            Fn fn = (Fn) m[0];
            String conf = (String) m[1];
            if (fn == null) { w.println(old + " ? " + kind + " " + conf + " oldFn=" + t[2]); continue; }
            List<Instruction> insts = body(fn.f);
            long fnRva = fn.f.getEntryPoint().getOffset() - base;
            if (kind.equals("entry")) {
                w.println(old + " " + String.format("%X", fnRva) + " entry " + conf);
            } else if (kind.equals("inside")) {
                long inoff = 0;
                for (int k = 6; k < t.length; ++k) if (t[k].startsWith("inoff=")) inoff = Long.parseLong(t[k].substring(6));
                if (idx < 0 || idx >= insts.size()) { w.println(old + " ? inside badindex " + conf); continue; }
                long rva = insts.get(idx).getAddress().getOffset() - base + inoff;
                w.println(old + " " + String.format("%X", rva) + " inside " + conf + " fn=" + String.format("%X", fnRva));
            } else {
                int op = -1;
                long delta = 0;
                for (int k = 6; k < t.length; ++k) {
                    if (t[k].startsWith("op=")) op = Integer.parseInt(t[k].substring(3));
                    if (t[k].startsWith("delta=")) delta = Long.parseLong(t[k].substring(6));
                }
                if (idx < 0 || idx >= insts.size()) { w.println(old + " ? data badindex " + conf); continue; }
                Instruction inst = insts.get(idx);
                Address to = null;
                if (op >= 0) {
                    Reference[] refs = inst.getOperandReferences(op);
                    if (refs.length > 0) to = refs[0].getToAddress();
                }
                if (to == null) {
                    for (Reference ref : inst.getReferencesFrom()) {
                        if (!ref.getReferenceType().isFlow()) { to = ref.getToAddress(); break; }
                    }
                }
                if (to == null) { w.println(old + " ? data noref " + conf); continue; }
                long rva = to.getOffset() - base + delta;
                w.println(old + " " + String.format("%X", rva) + " data " + conf + " fn=" + String.format("%X", fnRva));
            }
        }
        r.close();
        w.close();
        println("wrote " + args[1]);
    }
}
