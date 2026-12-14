package org.ainative.strategy.modules;

import java.nio.file.Files;
import java.nio.file.Path;
import java.util.HashMap;
import java.util.Map;
import java.util.function.Supplier;

/** Run against the same generated classes that the Fabric mod packages. */
public final class BehaviorRegression {
    public static void main(String[] args) throws Exception {
        var types = new HashMap<String, Class<?>>();
        for (var type : GameBehaviors.class.getDeclaredClasses()) types.put(type.getSimpleName(), type);
        int checked = 0;
        for (var line : Files.readAllLines(Path.of(args[0]))) {
            if (line.isBlank() || line.startsWith("#")) continue;
            var fields = line.split(" ");
            var type = types.remove(fields[0]);
            require(type != null, "Unexpected or duplicate policy " + fields[0]);
            var method = java.util.Arrays.stream(type.getDeclaredMethods())
                    .filter(m -> m.getName().equals("choose")).findFirst().orElseThrow();
            int n = method.getParameterCount();
            require(fields.length == 1 + (1 << n), "Missing expected combinations for " + fields[0]);
            for (int mask = 0; mask < (1 << n); mask++) {
                var facts = new Object[n];
                for (int bit = 0; bit < n; bit++) facts[bit] = (mask & (1 << (n - bit - 1))) != 0;
                String result = method.invoke(null, facts).toString().replace("_", "");
                require(result.equalsIgnoreCase(fields[mask + 1]), fields[0] + " at input " + mask);
                checked++;
            }
        }
        require(types.isEmpty(), "Untested policies " + types.keySet());
        verifyExploration();
        verifyRetreat();
        System.out.println("Passed " + checked + " policy combinations, exploration progress and hazard retreat");
    }

    private static void verifyExploration() {
        var watch = new ExplorationProgress<String, String>(4, 10);
        var stock = new HashMap<>(Map.of("supply", 1));
        watch.reset(5);
        require(!watch.stalled(5, "north", stock, false), "First area");
        require(!watch.stalled(6, "south", stock, false), "New area");
        require(watch.stalled(16, "north", stock, false), "Repeated area at deadline");
        stock.put("supply", 2);
        require(!watch.stalled(17, "north", stock, false), "Changed stock in the same inventory");
        require(!watch.stalled(28, "north", stock, true), "Active production");
        watch.reset(0);
        require(!watch.stalled(1, "north", Map.of(), false), "New session");
    }

    private static void verifyRetreat() {
        var retreat = new HazardRetreat<String>();
        Supplier<String> unexpected = () -> { throw new AssertionError("Unexpected rescan"); };
        require("move".equals(retreat.step(p -> false, () -> true, p -> "move", () -> "north", unexpected)), "Select refuge");
        require("north".equals(retreat.step(p -> true, () -> false, p -> p, unexpected, unexpected)), "Retain active route");
        require("fallback".equals(retreat.step(p -> true, () -> true, p -> null, () -> null, () -> "fallback")), "Stall and fallback");
        require(retreat.step(p -> false, () -> false, p -> p, unexpected, unexpected) == null, "End retreat");
    }

    private static void require(boolean condition, String message) {
        if (!condition) throw new AssertionError(message);
    }
}
