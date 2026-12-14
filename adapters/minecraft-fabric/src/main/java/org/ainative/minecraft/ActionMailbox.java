package org.ainative.minecraft;

import com.google.gson.Gson;
import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.Map;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.TimeoutException;
import org.slf4j.LoggerFactory;

/** One contiguous sequence per world entry. Game threads never perform mailbox I/O. */
final class ActionMailbox {
    record Result(String status, String reason, boolean dispatched, long client_tick, Object evidence) {}
    static final class Request {
        final JsonObject data;
        final CompletableFuture<Result> result = new CompletableFuture<>();
        volatile boolean cancel;
        Request(JsonObject data) { this.data = data; }
    }
    private static final Gson JSON = new Gson();
    final String session;
    private final Path directory;
    volatile Request current;
    private volatile boolean closed;

    ActionMailbox(Path root, String session) {
        this.session = session;
        directory = root.resolve(session);
        new Thread(this::run, "native-action-mailbox").start();
    }

    synchronized void close() {
        closed = true;
        if (current != null) current.result.complete(new Result("rejected","session_closed",false,0,null));
    }

    private synchronized boolean publish(Request request) {
        if (closed) return false;
        current = request;
        return true;
    }

    private void write(String name, Object value) throws IOException {
        Path temp = Files.createTempFile(directory, ".writing-", ".tmp");
        try {
            Files.writeString(temp, JSON.toJson(value) + "\n", StandardCharsets.UTF_8);
            Files.move(temp, directory.resolve(name), StandardCopyOption.ATOMIC_MOVE);
        } finally { Files.deleteIfExists(temp); }
    }

    private void run() {
        try {
            Files.createDirectories(directory.getParent());
            Files.createDirectory(directory);
            write("ready.json", Map.of("v",1,"session",session));
            long seq = 1;
            while (!closed) {
                Path path = directory.resolve(seq + ".request.json");
                if (!Files.isRegularFile(path, LinkOption.NOFOLLOW_LINKS)) {
                    Thread.sleep(15);
                    continue;
                }
                Result result;
                try {
                    byte[] bytes;
                    try (var in = Files.newInputStream(path, LinkOption.NOFOLLOW_LINKS)) { bytes = in.readNBytes(8193); }
                    if (bytes.length > 8192) throw new IllegalArgumentException("request_too_large");
                    JsonObject data = JsonParser.parseString(new String(bytes, StandardCharsets.UTF_8)).getAsJsonObject();
                    if (!session.equals(ActionControl.string(data,"session")) ||
                            ActionControl.integer(data,"v",1,1) != 1 || ActionControl.integer(data,"seq",1,Long.MAX_VALUE) != seq)
                        throw new IllegalArgumentException("wrong_envelope");
                    Request request = new Request(data);
                    Path cancel = directory.resolve(seq + ".cancel");
                    request.cancel = Files.exists(cancel);
                    if (!publish(request)) result = new Result("rejected","session_closed",false,0,null);
                    else {
                        while (!request.result.isDone()) {
                            request.cancel = Files.exists(cancel);
                            try { request.result.get(20, TimeUnit.MILLISECONDS); }
                            catch (TimeoutException waiting) { /* poll for cancellation */ }
                        }
                        result = request.result.join();
                    }
                } catch (RuntimeException invalid) {
                    result = new Result("rejected","invalid_envelope",false,0,null);
                }
                write(seq + ".receipt.json", Map.of("v",1,"session",session,"seq",seq,"result",result));
                current = null;
                seq++;
            }
            write("closed.json", Map.of("v",1,"session",session,"next_seq",seq));
        } catch (Exception failure) {
            closed = true;
            if (current != null) current.cancel = true;
            LoggerFactory.getLogger("native_observation").error("Action mailbox stopped",failure);
        }
    }
}
