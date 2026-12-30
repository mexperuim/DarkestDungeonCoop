// The code of every lambda a function declares: its std::function vtable's _Do_call.
//
// MSVC names those vtables after the enclosing function, so "what does step 3 of
// InvestigateCurio do" is a symbol search away.
//
// Usage: -postScript ListLambdas.java <part of the enclosing function's name>
//
//@category DarkestDungeon
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.symbol.Symbol;
import ghidra.program.model.symbol.SymbolIterator;

public class ListLambdas extends GhidraScript {
    @Override
    public void run() throws Exception {
        String want = getScriptArgs()[0];
        SymbolIterator it = currentProgram.getSymbolTable().getAllSymbols(false);
        while (it.hasNext() && !monitor.isCancelled()) {
            Symbol s = it.next();
            if (!s.getName().contains("vftable")) continue;
            String full = s.getName(true);
            if (!full.contains(want) || !full.contains("lambda")) continue;
            Address at = s.getAddress();
            StringBuilder b = new StringBuilder();
            for (int i = 0; i < 3; ++i) b.append(Long.toHexString(getLong(at.add(8L * i)))).append(' ');
            int k = full.indexOf("lambda_");
            int f = full.indexOf(want);
            println("vt " + at + "  call " + b.toString().trim().split(" ")[2] + "  " +
                    full.substring(f, Math.min(full.length(), k + 10)));
        }
    }
}
