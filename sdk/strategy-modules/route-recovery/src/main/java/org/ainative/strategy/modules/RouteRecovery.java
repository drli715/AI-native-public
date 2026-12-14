package org.ainative.strategy.modules;

import java.util.HashMap;
import java.util.Map;

/** Tracks progress toward a route target and temporarily backs off from stalled targets. */
public final class RouteRecovery<T> {
    private final int stallTicks;
    private final int retryTicks;
    private final int maxSampleGap;
    private final double minimumProgress;
    private final Map<T, Long> retryAfter = new HashMap<>();
    private T target;
    private long lastTick;
    private int stalledTicks;
    private double bestDistance;

    public RouteRecovery(int stallTicks, int retryTicks, int maxSampleGap, double minimumProgress) {
        this.stallTicks = stallTicks;
        this.retryTicks = retryTicks;
        this.maxSampleGap = maxSampleGap;
        this.minimumProgress = minimumProgress;
    }

    public boolean canRetry(T candidate, long tick) {
        return retryAfter.getOrDefault(candidate, Long.MIN_VALUE) <= tick;
    }

    public void clearTarget() {
        target = null;
    }

    /** Returns true when the target stalls. The candidate must have stable equality and hashing. */
    public boolean recordProgress(T candidate, long tick, double remainingDistance) {
        if (!candidate.equals(target) || tick - lastTick > maxSampleGap
                || remainingDistance + minimumProgress < bestDistance) {
            target = candidate;
            bestDistance = remainingDistance;
            stalledTicks = 0;
        } else if (tick > lastTick && ++stalledTicks >= stallTicks) {
            retryAfter.values().removeIf(expiry -> expiry <= tick);
            retryAfter.put(candidate, tick + retryTicks);
            clearTarget();
            return true;
        }
        lastTick = tick;
        return false;
    }
}
