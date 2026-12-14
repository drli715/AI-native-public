package org.ainative.strategy.modules;

import java.util.HashSet;
import java.util.Map;
import java.util.Set;

/** Track productive work by stock changes or new areas, even if the actor keeps moving in circles. */
public final class ExplorationProgress<Area, Item> {
    private final int areaLimit;
    private final long idleTicks;
    private final Set<Area> visited = new HashSet<>();
    private Map<Item, Integer> previousStock = Map.of();
    private long lastProgress;

    public ExplorationProgress(int areaLimit, long idleTicks) {
        if (areaLimit < 1 || idleTicks < 1) throw new IllegalArgumentException("Expected positive progress limits");
        this.areaLimit = areaLimit;
        this.idleTicks = idleTicks;
    }

    public void reset(long tick) {
        visited.clear();
        previousStock = Map.of();
        lastProgress = tick;
    }

    public boolean stalled(long tick, Area area, Map<Item, Integer> stock, boolean productiveWork) {
        if (tick < lastProgress) reset(tick);
        if (!stock.equals(previousStock)) {
            previousStock = Map.copyOf(stock);
            visited.clear();
            lastProgress = tick;
        }
        if (visited.size() > areaLimit) visited.clear();
        if (visited.add(area) || productiveWork) lastProgress = tick;
        return tick - lastProgress >= idleTicks;
    }
}
