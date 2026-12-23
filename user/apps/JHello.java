// apps-check java (0193): a JVM's hard parts under NOT. HotSpot's implicit null checks (a fault at address 0,
// turned into NullPointerException by its vectored/SEH handler), its stack guard pages (StackOverflowError), a
// thread pool, a file, a TCP socket on loopback. Prints "jhello: ok" when all are right.
import java.io.*;
import java.net.*;
import java.nio.file.*;
import java.util.concurrent.*;

public class JHello {
    static int depth;
    static void down() { depth++; down(); }

    public static void main(String[] a) throws Exception {
        boolean ok = true;
        System.out.println("jhello: java " + System.getProperty("java.version") + " on " + System.getProperty("os.name"));
        ExecutorService ex = Executors.newFixedThreadPool(4);
        Future<Long>[] f = new Future[4];
        for (int i = 0; i < 4; i++) {
            final long lo = i * 250000L + 1, hi = (i + 1) * 250000L;
            f[i] = ex.submit(() -> { long s = 0; for (long k = lo; k <= hi; k++) s += k; return s; });
        }
        long sum = 0;
        for (Future<Long> x : f) sum += x.get();
        ex.shutdown();
        System.out.println("jhello: threads sum " + sum);
        ok &= sum == 500000500000L;
        String s = a.length > 99 ? "" : null;
        try { System.out.println(s.length()); ok = false; }
        catch (NullPointerException e) { System.out.println("jhello: null pointer caught"); }
        try { down(); ok = false; }
        catch (StackOverflowError e) { System.out.println("jhello: stack overflow caught" + (depth > 1000 ? "" : " (shallow " + depth + ")")); ok &= depth > 1000; }
        Path p = Paths.get("jhello.txt");
        Files.writeString(p, "rainyday\n");
        String back = Files.readString(p);
        System.out.println("jhello: file " + back.trim());
        ok &= back.equals("rainyday\n");
        Files.delete(p);
        try (ServerSocket ss = new ServerSocket(0, 1, InetAddress.getLoopbackAddress())) {
            Thread t = new Thread(() -> {
                try (Socket c = ss.accept(); PrintWriter w = new PrintWriter(c.getOutputStream(), true)) { w.println("hi over tcp"); }
                catch (IOException e) { }
            });
            t.start();
            try (Socket c = new Socket(InetAddress.getLoopbackAddress(), ss.getLocalPort());
                 BufferedReader r = new BufferedReader(new InputStreamReader(c.getInputStream()))) {
                String l = r.readLine();
                System.out.println("jhello: socket " + l);
                ok &= "hi over tcp".equals(l);
            }
            t.join();
        }
        System.out.println("jhello: " + (ok ? "ok" : "differs"));
        System.exit(ok ? 0 : 1);
    }
}
