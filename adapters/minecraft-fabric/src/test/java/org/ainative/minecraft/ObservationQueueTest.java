package org.ainative.minecraft;

import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;
import java.util.Map;
import java.util.concurrent.TimeUnit;

/** Exercise overload deterministically without a game or a simulated disk delay. */
public final class ObservationQueueTest {
    public static void main(String[] args) throws Exception {
        Path root = Path.of(args[0]);
        Files.createDirectories(root);
        exercise(Files.createTempDirectory(root, "terminal-"), false);
        exercise(Files.createTempDirectory(root, "recovery-"), true);
    }

    private static void exercise(Path dir, boolean recover) throws Exception {
        ObservationFile file = new ObservationFile(dir);
        var server = file.new Source("server");
        try {
            // Hold only the queue monitor so the writer cannot dequeue until saturation is established.
            synchronized (file) {
                for (int tick = 1; tick < 256; tick++) {
                    server.begin(tick, "test");
                    server.add("player", Map.of("selected", tick % 9));
                    require(server.submit(), "premature overflow");
                }
                for (int tick = 256; tick <= 257; tick++) {
                    server.begin(tick, "test");
                    server.add("position", Map.of("x", tick));
                    require(server.submit(), "a consecutive position could not be coalesced");
                }
                server.begin(258, "test");
                server.add("inventory", Map.of("slots", List.of()));
                require(!server.submit(), "missing overload indication");
                if (!recover) file.close();
            }
            if (recover) {
                awaitRecords(dir, 256);
                require(server.begin(259, "test"), "source did not request a new baseline");
                server.add("baseline", Map.of("reason", "gap"));
                server.add("inventory", Map.of("slots", List.of()));
                require(server.submit(), "restored capacity was not usable");
                file.close();
            }
            List<String> lines = awaitRecords(dir, recover ? 259 : 257);
            JsonObject position = record(lines, 255);
            require(position.get("seq").getAsLong() == 256 && position.get("server_tick").getAsLong() == 257,
                    "coalescing must preserve the sequence and keep the latest tick");
            JsonObject gap = record(lines, 256);
            require(gap.get("type").getAsString().equals("gap") && gap.get("seq").getAsLong() == 258,
                    "missing terminal or recovery gap");
            var loss = gap.getAsJsonObject("data");
            require(loss.get("from").getAsLong() == 257 && loss.get("to").getAsLong() == 257,
                    "incorrect loss interval");
            if (recover) {
                require(record(lines, 257).get("type").getAsString().equals("baseline"), "missing baseline");
                require(record(lines, 258).get("seq").getAsInt() == 260, "sequence did not resume");
            }
        } finally {
            file.close();
        }
    }

    private static List<String> awaitRecords(Path dir, int minimum) throws Exception {
        long start = System.nanoTime();
        while (System.nanoTime() - start < TimeUnit.SECONDS.toNanos(10)) {
            try (var files = Files.list(dir)) {
                var path = files.findFirst();
                if (path.isPresent()) {
                    String content = Files.readString(path.get());
                    if (content.endsWith("\n")) {
                        var lines = content.lines().toList();
                        if (lines.size() >= minimum) return lines;
                    }
                }
            }
            Thread.sleep(10);
        }
        throw new AssertionError("timed out waiting for " + minimum + " complete records");
    }

    private static JsonObject record(List<String> lines, int index) {
        return JsonParser.parseString(lines.get(index)).getAsJsonObject();
    }

    private static void require(boolean ok, String message) {
        if (!ok) throw new AssertionError(message);
    }
}
