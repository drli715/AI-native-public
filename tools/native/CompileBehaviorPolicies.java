import java.io.IOException;
import java.nio.file.AtomicMoveNotSupportedException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashSet;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.stream.Collectors;

/** Compile ordered boolean decision tables with the JDK already used by both game builds. */
final class CompileBehaviorPolicies {
    private record Rule(List<String> cells, String action) {}
    private record Policy(String name, List<String> facts, List<Rule> rules) {}

    public static void main(String[] args) throws IOException {
        if (args.length < 3 || !(args[0].equals("java") || args[0].equals("rust"))) {
            throw new IllegalArgumentException("Expected java|rust, policy directory, output file and optional module names");
        }
        boolean java = args[0].equals("java");
        Path output = Path.of(args[2]).toAbsolutePath();
        var code = new StringBuilder("// Generated from sdk/strategy-modules/policies/*.csv.\n");
        if (java) code.append("package org.ainative.strategy.modules;\n\npublic final class GameBehaviors {\n    private GameBehaviors() {}\n");
        var selected = new HashSet<>(Arrays.asList(args).subList(3, args.length));
        boolean all = selected.isEmpty();
        try (var files = Files.list(Path.of(args[1]))) {
            var tables = files.filter(p -> p.getFileName().toString().endsWith(".csv")).sorted().toList();
            if (tables.isEmpty()) throw new IllegalArgumentException("No behavior tables");
            for (Path table : tables) {
                String filename = table.getFileName().toString();
                if (all || selected.remove(filename.substring(0, filename.length() - 4))) emit(read(table), java, code);
            }
        }
        if (!selected.isEmpty()) throw new IllegalArgumentException("Unknown behavior modules " + selected);
        if (java) code.append("}\n");
        Files.createDirectories(output.getParent());
        String source = code.toString();
        if (Files.exists(output) && Files.readString(output).equals(source)) return;
        Path temporary = Files.createTempFile(output.getParent(), output.getFileName().toString(), ".tmp");
        try {
            Files.writeString(temporary, source);
            try {
                Files.move(temporary, output, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
            } catch (AtomicMoveNotSupportedException e) {
                Files.move(temporary, output, StandardCopyOption.REPLACE_EXISTING);
            }
        } finally {
            Files.deleteIfExists(temporary);
        }
    }

    private static Policy read(Path path) throws IOException {
        var lines = Files.readAllLines(path);
        if (lines.size() < 2) throw new IllegalArgumentException("Empty decision table " + path);
        var header = Arrays.asList(lines.get(0).split(",", -1));
        var facts = header.subList(0, header.size() - 1);
        if (!header.get(header.size() - 1).equals("decision") || facts.isEmpty()
                || facts.stream().anyMatch(f -> !identifier(f)) || new HashSet<>(facts).size() != facts.size()) {
            throw new IllegalArgumentException("Invalid decision header in " + path);
        }
        var rules = new ArrayList<Rule>();
        boolean fallback = false;
        for (int i = 1; i < lines.size(); i++) {
            var fields = Arrays.asList(lines.get(i).split(",", -1));
            if (fallback || fields.size() != header.size()) throw new IllegalArgumentException("Invalid row in " + path + " at " + (i + 1));
            var cells = fields.subList(0, facts.size());
            String action = fields.get(facts.size());
            if (!identifier(action) || cells.stream().anyMatch(c -> !List.of("0", "1", "*").contains(c))) {
                throw new IllegalArgumentException("Invalid condition or action in " + path + " at " + (i + 1));
            }
            fallback = cells.stream().allMatch("*"::equals);
            rules.add(new Rule(cells, action));
        }
        if (!fallback) throw new IllegalArgumentException("Missing final fallback in " + path);
        String name = path.getFileName().toString().replaceFirst("\\.csv$", "").replace('-', '_');
        if (!identifier(name)) throw new IllegalArgumentException("Invalid behavior name " + name);
        return new Policy(pascal(name), facts, rules);
    }

    private static boolean identifier(String value) {
        return value.matches("[a-z][a-z0-9]*(_[a-z][a-z0-9]*)*");
    }

    private static String pascal(String value) {
        return Arrays.stream(value.split("_")).map(s -> Character.toUpperCase(s.charAt(0)) + s.substring(1))
                .collect(Collectors.joining());
    }

    private static void emit(Policy policy, boolean java, StringBuilder out) {
        String name = policy.name();
        var actions = new LinkedHashSet<String>();
        for (Rule rule : policy.rules()) actions.add(java ? rule.action().toUpperCase(Locale.ROOT) : pascal(rule.action()));
        String parameters = policy.facts().stream().map(f -> java ? "boolean " + f : f + ": bool").collect(Collectors.joining(", "));
        if (java) {
            out.append("\n    public enum ").append(name).append(" {\n        ").append(String.join(", ", actions)).append(";\n");
            out.append("        public static ").append(name).append(" choose(").append(parameters).append(") {\n");
        } else {
            out.append("\n#[derive(Clone, Copy, Debug, Eq, PartialEq)]\npub enum ").append(name).append(" { ").append(String.join(", ", actions)).append(" }\n");
            out.append("impl ").append(name).append(" {\n    pub fn choose(").append(parameters).append(") -> Self {\n");
        }
        for (Rule rule : policy.rules()) {
            var conditions = new ArrayList<String>();
            for (int i = 0; i < rule.cells().size(); i++) {
                String cell = rule.cells().get(i);
                if (!cell.equals("*")) conditions.add((cell.equals("0") ? "!" : "") + policy.facts().get(i));
            }
            String condition = String.join(" && ", conditions);
            if (java) {
                out.append("            ");
                if (!condition.isEmpty()) out.append("if (").append(condition).append(") ");
                out.append("return ").append(rule.action().toUpperCase(Locale.ROOT)).append(";\n");
            } else {
                out.append("        ");
                if (!condition.isEmpty()) out.append("if ").append(condition).append(" { return ");
                out.append("Self::").append(pascal(rule.action()));
                out.append(condition.isEmpty() ? "\n" : "; }\n");
            }
        }
        out.append(java ? "        }\n    }\n" : "    }\n}\n");
    }
}
