package org.ainative.gamer;

import adris.altoclef.tasksystem.Task;
import adris.altoclef.AltoClef;
import adris.altoclef.tasks.speedrun.DragonBreathTracker;
import net.minecraft.client.MinecraftClient;
import net.minecraft.entity.AreaEffectCloudEntity;
import net.minecraft.util.math.BlockPos;
import net.minecraft.util.math.Box;
import net.minecraft.world.Heightmap;
import org.ainative.strategy.modules.HazardRetreat;

/** Keep both the player and the intended work site clear before retrying a placement. */
final class DragonBreath {
    private static final int[][] REFUGES={{1,0},{1,1},{0,1},{-1,1},{-1,0},{-1,-1},{0,-1},{1,-1}};
    private final DragonBreathTracker breath = new DragonBreathTracker();
    private final EndWaypoints routes = new EndWaypoints();
    private final HazardRetreat<BlockPos> retreat = new HazardRetreat<>();

    static boolean unsafe(MinecraftClient c, BlockPos feet) {
        return c.world.getEntitiesByClass(AreaEffectCloudEntity.class, new Box(feet).expand(12), AreaEffectCloudEntity::isAlive)
                .stream().anyMatch(e -> near(e, feet.getX() + .5, feet.getY(), feet.getZ() + .5, 2));
    }

    Task retreat(MinecraftClient c) {
        var feet = c.player.getBlockPos();
        return retreat.step(point -> routes.available(c, point) && !point.equals(feet),
                () -> unsafe(c, feet), point -> routes.walk(c, point), () -> selectRefuge(c, feet), () -> {
                    breath.updateBreath(AltoClef.getInstance());
                    return breath.getRunAwayTask();
                });
    }

    private BlockPos selectRefuge(MinecraftClient c, BlockPos feet) {
        BlockPos refuge = null;
        // Prefer short routes on the same surface. Retain the selected cell instead of moving the goal each tick.
        double best = Double.POSITIVE_INFINITY;
        for (int radius : new int[]{7, 12, 16}) for (int[] direction : REFUGES) {
            int x = feet.getX() + radius * direction[0], z = feet.getZ() + radius * direction[1];
            if (!c.world.isChunkLoaded(x >> 4, z >> 4)) continue;
            int y = c.world.getTopY(Heightmap.Type.MOTION_BLOCKING, x, z);
            var destination = new BlockPos(x, y, z);
            if (Math.abs(y - feet.getY()) > 4 || !routes.available(c, destination)) continue;
            double score = Math.hypot(x - feet.getX(), z - feet.getZ()) + 2 * Math.abs(y - feet.getY());
            if (score < best) { best = score; refuge = destination; }
        }
        return refuge;
    }
    private static boolean near(AreaEffectCloudEntity cloud,double x,double y,double z,double margin) {
        return y<=cloud.getY()+1.0 && y+2>=cloud.getY()-.4 && Math.hypot(cloud.getX()-x,cloud.getZ()-z)<cloud.getRadius()+margin;
    }
}
