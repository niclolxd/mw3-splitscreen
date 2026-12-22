// ExportAll.java: Ghidra headless post-script. Writes decompiled C of every function, the function list and defined strings to the folder given as script argument.
import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.*;
import ghidra.program.model.listing.*;
import ghidra.program.model.data.StringDataInstance;
import java.io.*;

public class ExportAll extends GhidraScript {
    @Override
    public void run() throws Exception {
        String out = getScriptArgs()[0];
        new File(out).mkdirs();
        Listing listing = currentProgram.getListing();
        try (PrintWriter s = new PrintWriter(new FileWriter(out + "/strings.txt"))) {
            for (Data d : listing.getDefinedData(true)) {
                StringDataInstance sdi = StringDataInstance.getStringDataInstance(d);
                if (sdi != StringDataInstance.NULL_INSTANCE) {
                    String v = sdi.getStringValue();
                    if (v != null) s.println(d.getAddress() + "\t" + v.replace("\n", "\\n"));
                }
            }
        }
        DecompInterface di = new DecompInterface();
        di.openProgram(currentProgram);
        FunctionIterator it = listing.getFunctions(true);
        int n = 0, part = 0;
        PrintWriter fl = new PrintWriter(new FileWriter(out + "/functions.txt"));
        PrintWriter c = new PrintWriter(new FileWriter(out + "/decomp_" + part + ".c"));
        while (it.hasNext() && !monitor.isCancelled()) {
            Function f = it.next();
            fl.println(f.getEntryPoint() + "\t" + f.getName() + "\t" + f.getBody().getNumAddresses());
            DecompileResults r = di.decompileFunction(f, 60, monitor);
            c.println("// ===== " + f.getName() + " @ " + f.getEntryPoint());
            if (r != null && r.decompileCompleted()) c.println(r.getDecompiledFunction().getC());
            else c.println("// (decompile failed)");
            if (++n % 4000 == 0) { c.close(); part++; c = new PrintWriter(new FileWriter(out + "/decomp_" + part + ".c")); println("decompiled " + n); }
        }
        c.close(); fl.close(); di.dispose();
        println("done: " + n + " functions");
    }
}
