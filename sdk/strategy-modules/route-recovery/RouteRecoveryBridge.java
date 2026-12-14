package org.ainative.strategy.modules;

import java.io.BufferedReader;
import java.io.BufferedWriter;
import java.io.IOException;
import java.io.InputStreamReader;
import java.io.OutputStreamWriter;
import java.nio.charset.StandardCharsets;

/** Local line protocol for hosts that cannot directly call the Java route module. */
public final class RouteRecoveryBridge {
    private RouteRecoveryBridge() {}

    public static void main(String[] args) throws IOException {
        if (args.length != 5 || !args[0].matches("[A-Za-z0-9_-]{1,128}")) {
            throw new IllegalArgumentException("Expected a run ID and route recovery config");
        }
        int stallTicks = Integer.parseInt(args[1]);
        int retryTicks = Integer.parseInt(args[2]);
        int maxSampleGap = Integer.parseInt(args[3]);
        double minimumProgress = Double.parseDouble(args[4]);
        if (stallTicks <= 0 || retryTicks <= 0 || maxSampleGap <= 0
                || !Double.isFinite(minimumProgress) || minimumProgress <= 0) {
            throw new IllegalArgumentException("Route recovery config must be positive and finite");
        }

        var recovery = new RouteRecovery<Long>(stallTicks, retryTicks, maxSampleGap, minimumProgress);
        var input = new BufferedReader(new InputStreamReader(System.in, StandardCharsets.US_ASCII));
        var output = new BufferedWriter(new OutputStreamWriter(System.out, StandardCharsets.US_ASCII));
        respond(output, "ready 1 route-recovery " + args[0]);
        String line;
        while ((line = input.readLine()) != null) {
            if (line.equals("close")) {
                respond(output, "closed");
                return;
            }
            if (line.equals("clear")) {
                recovery.clearTarget();
                respond(output, "cleared");
                continue;
            }

            String[] fields = line.split(" ", -1);
            if (fields.length != 4 || !fields[0].equals("sample")) {
                throw new IOException("Invalid route recovery request");
            }
            long candidate = Long.parseUnsignedLong(fields[1]);
            long tick = Long.parseLong(fields[2]);
            double distance = Double.parseDouble(fields[3]);
            if (tick < 0 || tick > Long.MAX_VALUE - retryTicks || !Double.isFinite(distance) || distance < 0) {
                throw new IOException("Invalid route recovery sample");
            }
            if (!recovery.canRetry(candidate, tick)) {
                respond(output, "cooling-down");
            } else if (recovery.recordProgress(candidate, tick, distance)) {
                respond(output, "stalled");
            } else {
                respond(output, "continue");
            }
        }
    }

    private static void respond(BufferedWriter output, String response) throws IOException {
        output.write(response);
        output.newLine();
        output.flush();
    }
}
