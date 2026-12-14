package org.ainative.minecraft;

import com.google.gson.Gson;
import java.io.BufferedWriter;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.UUID;
import org.slf4j.LoggerFactory;

/** A queue entry is one complete source tick, including any recovery baseline. */
final class ObservationFile {
    record Event(int v, String session, String source, long seq, Long client_tick, Long server_tick,
                 String dim, String type, Object data) {
        Event withSequence(long number) {
            return new Event(v, session, source, number, client_tick, server_tick, dim, type, data);
        }
    }

    private static final int CAPACITY = 256;
    private static final Gson JSON = new Gson();
    private final String id = UUID.randomUUID().toString();
    private final ArrayDeque<List<Event>> queue = new ArrayDeque<>();
    private final Map<String, Event> trailingGaps = new HashMap<>();
    private boolean closing;
    private volatile boolean failed;
    private int peak;
    private long dropped;
    private long coalesced;
    private final long started = System.nanoTime();
    private final int writerDelay = Math.min(1000, Math.max(0, Integer.getInteger("native.observation.writerDelayMs", 0)));
    final Timing clientTime = new Timing();
    final Timing serverTime = new Timing();

    /** Logarithmic histogram with eight bins per power of two, reported as upper bounds. */
    static final class Timing {
        private final long[] bins = new long[64 * 8];
        private long count;

        synchronized void record(long nanos) {
            long n = Math.max(1, nanos);
            int exponent = 63 - Long.numberOfLeadingZeros(n);
            int fraction = (int) ((n - (1L << exponent)) / (double) (1L << exponent) * 8);
            bins[8 * exponent + fraction]++;
            count++;
        }

        synchronized String summary() {
            List<Long> bounds = new ArrayList<>();
            for (int percentile : new int[]{50, 95, 99}) {
                long target = (count * percentile + 99) / 100;
                long seen = 0;
                for (int i = 0; i < bins.length; i++) {
                    seen += bins[i];
                    if (seen >= target) {
                        bounds.add(count == 0 ? 0L : (long) Math.ceil(Math.scalb(1.0 + (i % 8 + 1) / 8.0, i / 8)));
                        break;
                    }
                }
            }
            return count + " samples, p50/p95/p99 ns <= " + bounds;
        }
    }

    ObservationFile(Path directory) {
        Thread writer = new Thread(() -> write(directory), "native-observation-writer");
        writer.start();
    }

    boolean failed() { return failed; }
    String sessionId() { return id; }

    synchronized void close() {
        closing = true;
        notifyAll();
    }

    private synchronized List<Event> take() throws InterruptedException {
        while (queue.isEmpty() && !closing) wait();
        if (!queue.isEmpty()) return queue.removeFirst();
        List<Event> gaps = List.copyOf(trailingGaps.values());
        trailingGaps.clear();
        return gaps;
    }

    private void write(Path directory) {
        try {
            Files.createDirectories(directory);
            Path path = directory.resolve(id + ".jsonl");
            try (BufferedWriter out = Files.newBufferedWriter(path, StandardCharsets.UTF_8,
                    StandardOpenOption.CREATE_NEW, StandardOpenOption.WRITE)) {
                while (true) {
                    List<Event> batch = take();
                    if (batch.isEmpty()) break;
                    if (writerDelay > 0) Thread.sleep(writerDelay);
                    for (Event event : batch) {
                        out.write(JSON.toJson(event));
                        out.write('\n');
                    }
                    out.flush();
                }
            }
            long bytes = Files.size(path);
            LoggerFactory.getLogger("native_observation").info(
                "Observation {} closed. Queue peak {}, dropped records {}, coalesced positions {}, bytes {}, bytes/min {}. Client {}. Server {}.",
                id, peak, dropped, coalesced, bytes, Math.round(bytes * 60e9 / (System.nanoTime() - started)),
                clientTime.summary(), serverTime.summary());
        } catch (IOException | InterruptedException | RuntimeException ex) {
            failed = true;
            close();
            LoggerFactory.getLogger("native_observation").error("Observation writer stopped", ex);
        }
    }

    /** Each source belongs exclusively to its game thread. */
    final class Source {
        private final String name;
        private long seq;
        private long missingFrom;
        private long tick;
        private String dim;
        private final List<Event> batch = new ArrayList<>();

        Source(String name) { this.name = name; }

        boolean begin(long tick, String dim) {
            this.tick = tick;
            this.dim = dim;
            batch.clear();
            if (missingFrom == 0) return false;
            add("gap", Map.of("from", missingFrom, "to", seq));
            return true;
        }

        private Event event(long number, String type, Object data) {
            return new Event(1, id, name, number, name.equals("client") ? tick : null,
                    name.equals("server") ? tick : null, dim, type, data);
        }

        long add(String type, Object data) {
            batch.add(event(++seq, type, data));
            return seq;
        }

        boolean submit() {
            if (batch.isEmpty()) return true;
            synchronized (ObservationFile.this) {
                if (closing) return false;
                if (queue.size() >= CAPACITY - 1 && batch.size() == 1
                        && batch.get(0).type().equals("position")) {
                    List<Event> tail = queue.peekLast();
                    if (tail.size() == 1 && tail.get(0).type().equals("position")) {
                        queue.removeLast();
                        queue.addLast(List.of(batch.get(0).withSequence(--seq)));
                        coalesced++;
                        return true;
                    }
                }
                if (queue.size() == CAPACITY) {
                    if (missingFrom == 0) missingFrom = batch.get(0).seq();
                    dropped += batch.size();
                    trailingGaps.put(name, event(seq + 1, "gap", Map.of("from", missingFrom, "to", seq)));
                    return false;
                }
                queue.addLast(List.copyOf(batch));
                peak = Math.max(peak, queue.size());
                trailingGaps.remove(name);
                missingFrom = 0;
                ObservationFile.this.notifyAll();
                return true;
            }
        }
    }
}
