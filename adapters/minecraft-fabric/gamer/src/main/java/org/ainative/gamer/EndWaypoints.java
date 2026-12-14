package org.ainative.gamer;

import adris.altoclef.tasksystem.Task;
import net.minecraft.client.MinecraftClient;
import net.minecraft.util.math.BlockPos;
import net.minecraft.util.math.Direction;
import net.minecraft.util.math.Vec3d;
import org.ainative.strategy.modules.RouteRecovery;
import org.slf4j.LoggerFactory;

/** Retain an End walking target while it is useful and back off from unreachable cells. */
final class EndWaypoints {
    private static final int STALL_TICKS = 120;
    private static final int RETRY_TICKS = 400;
    private static final int MAX_SAMPLE_GAP = 2;
    private static final double MINIMUM_PROGRESS = .4;
    private final RouteRecovery<BlockPos> recovery =
            new RouteRecovery<>(STALL_TICKS, RETRY_TICKS, MAX_SAMPLE_GAP, MINIMUM_PROGRESS);

    static boolean standingSpace(MinecraftClient c, BlockPos feet) {
        return c.world.isChunkLoaded(feet.getX() >> 4, feet.getZ() >> 4)
                && c.world.getBlockState(feet.down()).isSideSolidFullSquare(c.world, feet.down(), Direction.UP)
                && c.world.getBlockState(feet).getCollisionShape(c.world, feet).isEmpty()
                && c.world.getBlockState(feet.up()).getCollisionShape(c.world, feet.up()).isEmpty()
                && c.world.getFluidState(feet).isEmpty();
    }

    boolean available(MinecraftClient c, BlockPos feet) {
        return feet != null && recovery.canRetry(feet, c.world.getTime())
                && standingSpace(c, feet) && !DragonBreath.unsafe(c, feet);
    }

    Task walk(MinecraftClient c, BlockPos feet) {
        if (feet.equals(c.player.getBlockPos())) {
            recovery.clearTarget();
            return null;
        }
        long tick = c.world.getTime();
        double distance = c.player.getPos().distanceTo(Vec3d.ofBottomCenter(feet));
        if (recovery.recordProgress(feet.toImmutable(), tick, distance)) {
            LoggerFactory.getLogger("mc_ai_gamer").info("End route stalled at {}; trying another waypoint", feet.toShortString());
            return null;
        }
        return new FountainCover.StandAt(feet);
    }
}
