// Decompiles every function that calls the named functions (imports by name) or that contains
// the given addresses. Args: <output file> <name or 0xaddress>...
//@category EoH
import java.io.PrintWriter;
import java.util.LinkedHashSet;
import java.util.Set;

import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileResults;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.symbol.Reference;
import ghidra.program.model.symbol.Symbol;

public class DecompCallers extends GhidraScript {
	@Override
	public void run() throws Exception {
		String[] args = getScriptArgs();
		DecompInterface decomp = new DecompInterface();
		decomp.openProgram(currentProgram);
		try (PrintWriter w = new PrintWriter(args[0])) {
			for (int a = 1; a < args.length; a++) {
				String name = args[a];
				Set<Function> callers = new LinkedHashSet<>();
				if (name.startsWith("ref:0x")) {
					Address at = toAddr(Long.parseLong(name.substring(6), 16));
					for (Reference r : getReferencesTo(at)) {
						Function f = getFunctionContaining(r.getFromAddress());
						if (f != null) {
							callers.add(f);
						}
					}
				} else if (name.startsWith("0x")) {
					Address at = toAddr(Long.parseLong(name.substring(2), 16));
					Function f = getFunctionContaining(at);
					if (f != null) {
						callers.add(f);
					}
				} else {
					for (Symbol s : currentProgram.getSymbolTable().getSymbols(name)) {
						for (Reference r : getReferencesTo(s.getAddress())) {
							Function f = getFunctionContaining(r.getFromAddress());
							if (f != null && !f.isThunk()) {
								callers.add(f);
							}
							// calls through the PLT thunk
							if (f != null && f.isThunk()) {
								for (Reference r2 : getReferencesTo(f.getEntryPoint())) {
									Function g = getFunctionContaining(r2.getFromAddress());
									if (g != null) {
										callers.add(g);
									}
								}
							}
						}
					}
				}
				w.printf("==== %s: %d functions%n", name, callers.size());
				for (Function f : callers) {
					DecompileResults res = decomp.decompileFunction(f, 120, monitor);
					w.printf("%n---- %s @ %s (called from %d places)%n", f.getName(), f.getEntryPoint(),
						getReferencesTo(f.getEntryPoint()).length);
					w.println(res.decompileCompleted() ? res.getDecompiledFunction().getC() : "(failed)");
				}
			}
		}
		decomp.dispose();
	}
}
