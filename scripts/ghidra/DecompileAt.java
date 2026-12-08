// Decompile functions by address. Reusable - takes addresses as script args.
//
//   -postScript DecompileAt.java 140598ec0 140597280 ...
//
// Writes to reference/decomp_<first-addr>.txt so successive runs do not
// clobber each other.
//
//@category DarkestDungeon

import java.io.File;
import java.io.PrintWriter;
import java.util.ArrayList;
import java.util.List;

import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileResults;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.Function;

public class DecompileAt extends GhidraScript {

    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        if (args.length == 0) {
            println("usage: DecompileAt.java <addr> [addr ...]");
            return;
        }

        DecompInterface decomp = new DecompInterface();
        decomp.openProgram(currentProgram);

        List<String> out = new ArrayList<>();
        for (String a : args) {
            // Accept an address anywhere inside a function, not just its entry -
            // field-access scans hand us mid-function addresses.
            Function f = getFunctionAt(toAddr(a));
            if (f == null) {
                f = getFunctionContaining(toAddr(a));
            }
            String header = "================ " + a + " ================";
            out.add(header);
            println(header);

            if (f == null) {
                out.add("  no function at this address");
                continue;
            }
            out.add("name: " + f.getName());
            out.add("size: " + f.getBody().getNumAddresses());
            println("  " + f.getName() + "  size=" + f.getBody().getNumAddresses());

            DecompileResults res = decomp.decompileFunction(f, 240, monitor);
            if (res == null || !res.decompileCompleted()) {
                out.add("  decompile failed: "
                        + (res != null ? res.getErrorMessage() : "no result"));
                continue;
            }
            for (String ln : res.getDecompiledFunction().getC().split("\n")) {
                out.add(ln);
            }
            out.add("");
        }
        decomp.dispose();

        File f = new File("C:\\Games\\steamapps\\common\\DarkestDungeon\\_CoopModDev\\research\\decomp\\addr_" + args[0] + ".txt");
        f.getParentFile().mkdirs();
        try (PrintWriter pw = new PrintWriter(f)) {
            for (String s : out) {
                pw.println(s);
            }
        }
        println("wrote " + f);
    }
}
