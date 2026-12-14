package org.ainative.strategy.modules;

import java.util.function.BooleanSupplier;
import java.util.function.Function;
import java.util.function.Predicate;
import java.util.function.Supplier;

/** Retain a safe destination while escaping, then release it on arrival, invalidation or a stall. */
public final class HazardRetreat<Point> {
    private Point refuge;

    public <Action> Action step(Predicate<Point> canContinue, BooleanSupplier threatened,
            Function<Point, Action> approach, Supplier<Point> selectRefuge, Supplier<Action> fallback) {
        if (refuge != null && canContinue.test(refuge)) {
            Action movement = approach.apply(refuge);
            if (movement != null) return movement;
        }
        refuge = null;
        if (!threatened.getAsBoolean()) return null;
        refuge = selectRefuge.get();
        return refuge != null ? approach.apply(refuge) : fallback.get();
    }
}
