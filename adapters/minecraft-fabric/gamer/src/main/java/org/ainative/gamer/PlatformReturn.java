package org.ainative.gamer;

import adris.altoclef.tasksystem.Task;
import net.minecraft.block.Blocks;
import net.minecraft.client.MinecraftClient;
import net.minecraft.util.math.BlockPos;
import net.minecraft.util.math.Direction;

/** In ordinary survival, an empty stranded player can respawn at the real bed for bridge materials. */
final class PlatformReturn extends Task {
    private final BlockPos rim;
    private final Direction outward;
    private boolean stepping;

    private PlatformReturn(BlockPos rim,Direction outward) {this.rim=rim;this.outward=outward;}
    static boolean emptyAtSpawn(MinecraftClient c) {
        var p=c.player;
        return !c.world.getLevelProperties().isHardcore() && p.getInventory().isEmpty() && p.experienceLevel==0 &&
                p.experienceProgress==0 && p.isOnGround() && Math.abs(p.getX()-100.5)<=3 &&
                Math.abs(p.getZ()-.5)<=3 && c.world.getBlockState(p.getBlockPos().down()).isOf(Blocks.OBSIDIAN);
    }
    static PlatformReturn find(MinecraftClient c) {
        var base=c.player.getBlockPos();
        for(var pos:BlockPos.iterate(base.add(-5,0,-5),base.add(5,0,5))) {
            if(!c.world.getBlockState(pos.down()).isOf(Blocks.OBSIDIAN) ||
                    !c.world.isAir(pos) || !c.world.isAir(pos.up())) continue;
            for(var dir:Direction.Type.HORIZONTAL) {
                var edge=pos.offset(dir);
                if(!c.world.isAir(edge.up())) continue;
                int y=edge.getY();
                while(y>=c.world.getBottomY() && c.world.isAir(new BlockPos(edge.getX(),y,edge.getZ()))) y--;
                if(y<c.world.getBottomY()) return new PlatformReturn(pos.toImmutable(),dir);
            }
        }
        return null;
    }
    @Override protected Task onTick() {
        var c=MinecraftClient.getInstance();
        if(c.player==null || !c.player.isAlive() || c.world==null || c.player.getY()<rim.getY()-2) {
            release(c);return null;
        }
        if(!stepping && !emptyAtSpawn(c)) return null;
        if(!stepping && !rim.equals(c.player.getBlockPos())) return new FountainCover.StandAt(rim);
        stepping=true;
        c.player.setYaw(outward.asRotation());c.player.setPitch(25);
        c.options.sneakKey.setPressed(false);c.options.forwardKey.setPressed(true);
        return null;
    }
    private void release(MinecraftClient c) {if(stepping) c.options.forwardKey.setPressed(false);}
    @Override protected void onStart() {}
    @Override protected void onStop(Task next) {release(MinecraftClient.getInstance());}
    @Override protected boolean isEqual(Task other) {return this==other;}
    @Override protected String toDebugString() {return "Return empty-handed to the portal bed for bridge materials";}
}
