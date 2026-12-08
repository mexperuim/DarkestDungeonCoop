// Bulk-recover function names from lambda RTTI, without reversing anything.
//
// MSVC emits an RTTI type descriptor for every std::function that wraps a
// lambda, and the mangled name embeds the *enclosing* function's full
// signature. Ghidra's demangler turns that into readable text:
//
//   _Func_impl_no_alloc<`public: bool __cdecl
//       Battle::CheckAndClearOtherPlayerPlayedSkillFully(void) __ptr64'
//       ::`17'::<lambda_1>,void>::vftable
//
// Constructing that object writes the vftable pointer, so whatever code
// references it is the enclosing function. One xref walk over every such symbol
// turns "reverse it by hand" into a generated symbol map, and optionally
// renames the functions in the listing so future decompiles read properly.
//
//@category DarkestDungeon

import java.io.File;
import java.io.PrintWriter;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.symbol.Reference;
import ghidra.program.model.symbol.Symbol;
import ghidra.program.model.symbol.SymbolIterator;
import ghidra.program.model.symbol.SourceType;

public class HarvestLambdaNames extends GhidraScript {

    // "__cdecl Namespace::Class::Method(" -> Namespace::Class::Method
    private static final Pattern CALLCONV = Pattern.compile(
            "__(?:cdecl|thiscall|stdcall|fastcall)\\s+([A-Za-z_][\\w:~]*)\\s*\\(");
    // Fallback: any qualified name immediately before an argument list.
    private static final Pattern QUALIFIED = Pattern.compile(
            "([A-Za-z_][\\w]*(?:::[A-Za-z_~][\\w]*)+)\\s*\\(");

    private static String enclosingName(String demangled) {
        Matcher m = CALLCONV.matcher(demangled);
        if (m.find()) {
            return m.group(1);
        }
        m = QUALIFIED.matcher(demangled);
        if (m.find()) {
            return m.group(1);
        }
        return null;
    }

    @Override
    public void run() throws Exception {
        boolean doRename = true;

        // funcEntry -> recovered name
        Map<String, String> resolved = new LinkedHashMap<>();
        Map<String, Integer> sizes = new HashMap<>();
        int symbolsSeen = 0, withLambda = 0, parsed = 0, xrefsHit = 0;

        SymbolIterator it = currentProgram.getSymbolTable().getAllSymbols(true);
        while (it.hasNext() && !monitor.isCancelled()) {
            Symbol sym = it.next();
            String name = sym.getName(true);
            symbolsSeen++;

            if (name == null || !name.contains("lambda")) {
                continue;
            }
            withLambda++;

            String enclosing = enclosingName(name);
            if (enclosing == null || !enclosing.contains("::")) {
                continue;
            }
            parsed++;

            Address addr = sym.getAddress();
            Reference[] refs = getReferencesTo(addr);
            if (refs == null) {
                continue;
            }
            for (Reference ref : refs) {
                Function f = getFunctionContaining(ref.getFromAddress());
                if (f == null) {
                    continue;
                }
                String key = f.getEntryPoint().toString();
                // Tiny functions are the lambda's own _Do_call thunk, not the
                // enclosing function that built it.
                int size = (int) f.getBody().getNumAddresses();
                if (size < 48) {
                    continue;
                }
                if (!resolved.containsKey(key)) {
                    resolved.put(key, enclosing);
                    sizes.put(key, size);
                    xrefsHit++;
                }
            }
        }

        List<Map.Entry<String, String>> rows = new ArrayList<>(resolved.entrySet());
        rows.sort(Comparator.comparing(Map.Entry::getValue));

        int renamed = 0;
        if (doRename) {
            int tx = currentProgram.startTransaction("harvest lambda names");
            try {
                for (Map.Entry<String, String> e : rows) {
                    Function f = getFunctionAt(toAddr(e.getKey()));
                    if (f == null || !f.getName().startsWith("FUN_")) {
                        continue;
                    }
                    f.setName("dd_" + e.getValue().replace("::", "__"),
                              SourceType.ANALYSIS);
                    renamed++;
                }
            } finally {
                currentProgram.endTransaction(tx, true);
            }
        }

        File out = new File("C:\\Games\\steamapps\\common\\DarkestDungeon\\_CoopModDev\\research\\symbol_map_current.tsv");
        out.getParentFile().mkdirs();
        try (PrintWriter pw = new PrintWriter(out)) {
            pw.println("address\tsize\trecovered_name");
            for (Map.Entry<String, String> e : rows) {
                pw.printf("%s\t%d\t%s%n", e.getKey(), sizes.get(e.getKey()), e.getValue());
            }
        }

        println("symbols scanned      : " + symbolsSeen);
        println("containing 'lambda'  : " + withLambda);
        println("signature parsed     : " + parsed);
        println("functions recovered  : " + resolved.size());
        println("renamed in listing   : " + renamed);
        println("wrote " + out);
    }
}
