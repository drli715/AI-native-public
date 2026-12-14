package org.ainative.gamer;

import org.ainative.strategy.modules.GameBehaviors.InteractionReadiness;

import adris.altoclef.tasksystem.Task;
import net.minecraft.block.Blocks;
import net.minecraft.client.MinecraftClient;
import net.minecraft.entity.decoration.EndCrystalEntity;
import net.minecraft.item.PickaxeItem;
import net.minecraft.screen.slot.SlotActionType;
import net.minecraft.util.hit.HitResult;
import net.minecraft.util.math.BlockPos;
import net.minecraft.util.math.Direction;
import net.minecraft.util.math.Vec3d;
import net.minecraft.world.RaycastContext;

/** Break the cage, never the nearby crystal. Back away to bow range before firing. */
final class CageOpening extends Task {
    final int crystalId;
    private final BlockPos lower;
    private final Direction side;
    private BlockPos breaking;
    private boolean backedOff;
    private CageOpening(int id,BlockPos lower,Direction side) {crystalId=id;this.lower=lower;this.side=side;}

    static CageOpening find(MinecraftClient c,EndCrystalEntity crystal) {
        var center=crystal.getBlockPos();
        var toward=c.player.getPos().subtract(crystal.getPos());
        Direction side=Math.abs(toward.x)>Math.abs(toward.z)?(toward.x>0?Direction.EAST:Direction.WEST)
                :(toward.z>0?Direction.SOUTH:Direction.NORTH);
        for(int i=0;i<4;i++,side=side.rotateYClockwise()) {
            var base=center.offset(side,2);
            if(c.world.getBlockState(base).isOf(Blocks.IRON_BARS) || c.world.getBlockState(base.up()).isOf(Blocks.IRON_BARS))
                return new CageOpening(crystal.getId(),base,side);
        }
        return null;
    }
    @Override protected void onStart() {}
    @Override protected Task onTick() {
        var c=MinecraftClient.getInstance();
        if(c.player==null || c.world==null || c.currentScreen!=null) {stopMining(c);return null;}
        BlockPos target=c.world.getBlockState(lower).isOf(Blocks.IRON_BARS)?lower:lower.up();
        if(!c.world.getBlockState(target).isOf(Blocks.IRON_BARS)) {
            stopMining(c);
            // Same altitude and same face as the opening; the obsidian column cannot mask this shot.
            var away=lower.offset(side,15);
            if(away.isWithinDistance(c.player.getPos(),1.8)) {backedOff=true;return null;}
            return new FountainCover.StandAt(away);
        }
        if(breaking!=null && !breaking.equals(target)) stopMining(c);
        Vec3d aim=Vec3d.ofCenter(target);
        Vec3d delta=aim.subtract(c.player.getEyePos());
        var hit=c.world.raycast(new RaycastContext(c.player.getEyePos(),aim,RaycastContext.ShapeType.OUTLINE,
                RaycastContext.FluidHandling.NONE,c.player));
        boolean reachable = delta.lengthSquared() <= 19 && hit.getType() == HitResult.Type.BLOCK && hit.getBlockPos().equals(target);
        var interaction = InteractionReadiness.choose(reachable, c.player.getMainHandStack().getItem() instanceof PickaxeItem);
        if(interaction == InteractionReadiness.APPROACH) {
            stopMining(c);return new FountainCover.StandAt(lower.offset(side,2));
        }
        if(interaction == InteractionReadiness.PREPARE) {
            var inv=c.player.getInventory();
            for(var slot:c.player.playerScreenHandler.slots) if(slot.inventory==inv && slot.getStack().getItem() instanceof PickaxeItem) {
                if(slot.getIndex()<9) inv.selectedSlot=slot.getIndex();
                else c.interactionManager.clickSlot(0,slot.id,inv.selectedSlot,SlotActionType.SWAP,c.player);
                break;
            }
            return null;
        }
        c.player.setYaw((float)Math.toDegrees(-Math.atan2(delta.x,delta.z)));
        c.player.setPitch((float)Math.toDegrees(-Math.atan2(delta.y,Math.hypot(delta.x,delta.z))));
        if(breaking==null && c.interactionManager.attackBlock(target,hit.getSide())) {
            breaking=target;c.options.attackKey.setPressed(true);
        }
        return null;
    }
    private void stopMining(MinecraftClient c) {
        if(breaking!=null) {
            c.options.attackKey.setPressed(false);
            if(c.interactionManager!=null && c.interactionManager.isBreakingBlock()) c.interactionManager.cancelBlockBreaking();
            breaking=null;
        }
    }
    @Override public boolean isFinished() {return backedOff;}
    @Override protected void onStop(Task next) {stopMining(MinecraftClient.getInstance());}
    @Override protected boolean isEqual(Task other) {return other instanceof CageOpening o && o.crystalId==crystalId && lower.equals(o.lower);}
    @Override protected String toDebugString() {return "Open cage and retreat to bow range";}
}
