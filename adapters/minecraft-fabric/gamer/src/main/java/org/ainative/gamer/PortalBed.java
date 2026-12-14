package org.ainative.gamer;

import adris.altoclef.tasksystem.Task;
import java.util.function.Supplier;
import net.minecraft.block.BedBlock;
import net.minecraft.client.MinecraftClient;
import net.minecraft.item.BedItem;
import net.minecraft.network.packet.c2s.play.PlayerMoveC2SPacket;
import net.minecraft.screen.slot.SlotActionType;
import net.minecraft.util.Hand;
import net.minecraft.util.hit.HitResult;
import net.minecraft.util.math.BlockPos;
import net.minecraft.util.math.Direction;
import net.minecraft.util.math.Vec3d;
import net.minecraft.world.RaycastContext;

/** Place and use a bed on a solid two-block footprint; verify the actual player's respawn point. */
final class PortalBed extends Task {
    private final BlockPos center;
    private final Supplier<BlockPos> spawn;
    private final java.util.Map<BlockPos,Integer> retryAt=new java.util.HashMap<>();
    private int ticks,cooldown;
    PortalBed(BlockPos center,Supplier<BlockPos> spawn) {this.center=center;this.spawn=spawn;}
    @Override protected void onStart() {}
    @Override protected void onStop(Task next) {}
    @Override protected boolean isEqual(Task o) {return o instanceof PortalBed b && center.equals(b.center);}
    @Override protected String toDebugString() {return "Confirm respawn bed in portal room";}
    @Override public boolean isFinished() {
        var p=spawn.get();var c=MinecraftClient.getInstance();
        return p!=null && p.isWithinDistance(Vec3d.ofCenter(center),13) && c.world!=null &&
                c.world.getBlockState(p).getBlock() instanceof BedBlock;
    }
    @Override protected Task onTick() {
        var c=MinecraftClient.getInstance();ticks++;
        if(c.player==null || c.world==null || c.currentScreen!=null || c.player.isSleeping() || ticks<cooldown) return null;
        BlockPos nearest=bedAround(c),alternative=null;
        if(nearest!=null) {
            Vec3d target=Vec3d.ofBottomCenter(nearest).add(0,.27,0);
            if(c.player.getEyePos().squaredDistanceTo(target)<19 && canHit(c,nearest,target,null)) {
                use(c,nearest,target);cooldown=ticks+10;return null;
            }
            for(Direction dir:Direction.Type.HORIZONTAL) if(free(c,nearest.offset(dir))) return new FountainCover.StandAt(nearest.offset(dir));
        }
        double alt=Double.POSITIVE_INFINITY;
        for(var p:BlockPos.iterate(center.add(-8,-3,-8),center.add(8,4,8))) {
            if(!c.world.isChunkLoaded(p)) continue;
            if(retryAt.getOrDefault(p,0)>ticks || !free(c,p) ||
                    Math.abs(p.getX()-center.getX())<3 && Math.abs(p.getZ()-center.getZ())<3) continue;
            for(Direction side:Direction.Type.HORIZONTAL) {
                var head=p.offset(side);
                var stance=p.offset(side.getOpposite());
                if(!free(c,head) || !free(c,stance)) continue;
                Vec3d here=c.player.getEyePos();
                Vec3d target=Vec3d.ofCenter(p.down()).add(0,.499,0);
                var delta=target.subtract(here);
                float yaw=(float)Math.toDegrees(-Math.atan2(delta.x,delta.z));
                if(delta.lengthSquared()<=19 && Direction.fromRotation(yaw)==side &&
                        !c.player.getBoundingBox().intersects(new net.minecraft.util.math.Box(p)) &&
                        !c.player.getBoundingBox().intersects(new net.minecraft.util.math.Box(head)) && canHit(c,p.down(),target,Direction.UP)) {
                    if(equip(c)) {
                        setDebugState("Place bed at "+p.toShortString());
                        use(c,p.down(),target);
                        retryAt.put(p.toImmutable(),ticks+80);
                        cooldown=ticks+3;
                    }
                    return null;
                }
                double score=c.player.squaredDistanceTo(Vec3d.ofBottomCenter(stance));
                if(score<alt) {alt=score;alternative=stance.toImmutable();}
            }
        }
        return alternative==null?new FountainCover.StandAt(center.north(4)):new FountainCover.StandAt(alternative);
    }
    private BlockPos bedAround(MinecraftClient c) {
        BlockPos best=null;double dist=Double.POSITIVE_INFINITY;
        for(var p:BlockPos.iterate(center.add(-8,-3,-8),center.add(8,4,8))) {
            if(!(c.world.getBlockState(p).getBlock() instanceof BedBlock)) continue;
            double d=c.player.squaredDistanceTo(Vec3d.ofCenter(p));
            if(d<dist) {dist=d;best=p.toImmutable();}
        }
        return best;
    }
    private static boolean free(MinecraftClient c,BlockPos p) {
        return c.world.getBlockState(p).isAir() && c.world.getBlockState(p.up()).isAir() &&
                c.world.getBlockState(p.down()).isSideSolidFullSquare(c.world,p.down(),Direction.UP);
    }
    private static boolean canHit(MinecraftClient c,BlockPos pos,Vec3d target,Direction face) {
        var hit=c.world.raycast(new RaycastContext(c.player.getEyePos(),target,RaycastContext.ShapeType.OUTLINE,RaycastContext.FluidHandling.NONE,c.player));
        return hit.getType()==HitResult.Type.BLOCK && hit.getBlockPos().equals(pos) && (face==null || hit.getSide()==face);
    }
    private static void use(MinecraftClient c,BlockPos pos,Vec3d target) {
        var d=target.subtract(c.player.getEyePos());
        float yaw=(float)Math.toDegrees(-Math.atan2(d.x,d.z)),pitch=(float)Math.toDegrees(-Math.atan2(d.y,Math.hypot(d.x,d.z)));
        c.player.setYaw(yaw);c.player.setPitch(pitch);
        c.getNetworkHandler().sendPacket(new PlayerMoveC2SPacket.LookAndOnGround(yaw,pitch,c.player.isOnGround()));
        var hit=c.world.raycast(new RaycastContext(c.player.getEyePos(),target,RaycastContext.ShapeType.OUTLINE,RaycastContext.FluidHandling.NONE,c.player));
        if(hit.getBlockPos().equals(pos)) c.interactionManager.interactBlock(c.player,Hand.MAIN_HAND,hit);
    }
    private static boolean equip(MinecraftClient c) {
        if(c.player.getMainHandStack().getItem() instanceof BedItem) return true;
        var inv=c.player.getInventory();
        for(var s:c.player.playerScreenHandler.slots) if(s.inventory==inv && s.getStack().getItem() instanceof BedItem) {
            if(s.getIndex()<9) inv.selectedSlot=s.getIndex();else c.interactionManager.clickSlot(0,s.id,inv.selectedSlot,SlotActionType.SWAP,c.player);
            break;
        }
        // The client predicts the slot swap immediately, and sends it before the subsequent use packet.
        return c.player.getMainHandStack().getItem() instanceof BedItem;
    }
}
