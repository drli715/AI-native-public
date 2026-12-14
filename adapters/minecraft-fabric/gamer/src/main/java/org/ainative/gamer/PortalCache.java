package org.ainative.gamer;

import adris.altoclef.tasksystem.Task;
import net.minecraft.block.Blocks;
import net.minecraft.client.MinecraftClient;
import net.minecraft.item.ItemStack;
import net.minecraft.item.Items;
import net.minecraft.screen.GenericContainerScreenHandler;
import net.minecraft.screen.slot.SlotActionType;
import net.minecraft.util.Hand;
import net.minecraft.util.hit.HitResult;
import net.minecraft.util.math.BlockPos;
import net.minecraft.util.math.Direction;
import net.minecraft.util.math.Vec3d;
import net.minecraft.world.RaycastContext;

/** A real chest holds spare bridge blocks while the first loadout is in the End. */
final class PortalCache extends Task {
    private final BlockPos bed;
    private final boolean withdraw;
    private BlockPos chest;
    private boolean done,opened;
    private int ticks,nextClick;

    PortalCache(BlockPos bed,boolean withdraw) {
        this.bed=bed;this.withdraw=withdraw;chest=SurvivalChallenge.cachePosition();
    }
    static boolean building(ItemStack s) {
        return s.isOf(Items.COBBLESTONE) || s.isOf(Items.COBBLED_DEEPSLATE) || s.isOf(Items.NETHERRACK) ||
                s.isOf(Items.END_STONE) || s.isOf(Items.DIRT) || s.isOf(Items.STONE_BRICKS);
    }
    @Override protected void onStart() {}
    @Override public boolean isFinished() {return done || ticks>400;}
    @Override protected boolean isEqual(Task other) {return this==other;}
    @Override protected String toDebugString() {return withdraw?"Retrieve the portal bridge reserve":"Stock the portal bridge reserve";}
    @Override protected Task onTick() {
        var c=MinecraftClient.getInstance();ticks++;
        if(c.player==null || c.world==null || bed==null) {done=true;return null;}
        if(ticks<nextClick) return null;
        if(opened && c.player.currentScreenHandler instanceof GenericContainerScreenHandler h) {
            int chestSlots=9*h.getRows();
            if(!h.getCursorStack().isEmpty()) {
                if(building(h.getCursorStack()) && !withdraw)
                    for(int i=0;i<chestSlots;i++) if(!h.getSlot(i).hasStack()) {click(c,h,i,0,SlotActionType.PICKUP);break;}
                return null;
            }
            for(int i=0;i<chestSlots;i++) if(building(h.getSlot(i).getStack())) {
                if(withdraw) click(c,h,i,0,SlotActionType.QUICK_MOVE);
                done=true;return null;
            }
            if(!withdraw) {
                int total=c.player.getInventory().main.stream().filter(PortalCache::building).mapToInt(ItemStack::getCount).sum();
                for(int i=chestSlots;i<h.slots.size();i++) {
                    var stack=h.getSlot(i).getStack();
                    if(building(stack) && stack.getCount()>=16 && total>=48) {
                        if(total-stack.getCount()>=32) click(c,h,i,0,SlotActionType.QUICK_MOVE);
                        else if(stack.getCount()>=32) click(c,h,i,1,SlotActionType.PICKUP);
                        else continue;
                        return null;
                    }
                }
            }
            done=true;return null;
        }
        if(c.currentScreen!=null) return null;
        if(chest==null) {
            if(withdraw || c.player.getInventory().count(Items.CHEST)==0) {done=true;return null;}
            double nearest=Double.POSITIVE_INFINITY;
            for(var p:BlockPos.iterate(bed.add(-4,-1,-4),bed.add(4,1,4))) {
                if(!c.world.isAir(p) || !c.world.isAir(p.up()) || bed.getSquaredDistance(p)<4 ||
                        new net.minecraft.util.math.Box(p).intersects(c.player.getBoundingBox()) ||
                        !c.world.getBlockState(p.down()).isSideSolidFullSquare(c.world,p.down(),Direction.UP) ||
                        c.world.getBlockState(p.down()).isOf(Blocks.END_PORTAL_FRAME)) continue;
                double d=c.player.squaredDistanceTo(Vec3d.ofCenter(p));
                if(d<nearest) {chest=p.toImmutable();nearest=d;}
            }
            if(chest==null) {done=true;return null;}
        }
        if(!c.world.getBlockState(chest).isOf(Blocks.CHEST)) {
            if(withdraw || !c.world.isAir(chest) || c.player.getInventory().count(Items.CHEST)==0) {done=true;return null;}
            if(FountainCover.tryPlace(c,chest,Items.CHEST)) {nextClick=ticks+4;return null;}
            return new FountainCover.StandAt(bed.up());
        }
        SurvivalChallenge.rememberCache(chest);
        var aim=Vec3d.ofCenter(chest);
        var hit=c.world.raycast(new RaycastContext(c.player.getEyePos(),aim,RaycastContext.ShapeType.OUTLINE,RaycastContext.FluidHandling.NONE,c.player));
        if(c.player.getEyePos().squaredDistanceTo(aim)>18 || hit.getType()!=HitResult.Type.BLOCK || !chest.equals(hit.getBlockPos()))
            return new FountainCover.StandAt(chest.up());
        c.interactionManager.interactBlock(c.player,Hand.MAIN_HAND,hit);opened=true;nextClick=ticks+5;return null;
    }
    private void click(MinecraftClient c,GenericContainerScreenHandler h,int slot,int button,SlotActionType type) {
        c.interactionManager.clickSlot(h.syncId,slot,button,type,c.player);nextClick=ticks+4;
    }
    @Override protected void onStop(Task next) {
        var c=MinecraftClient.getInstance();
        if(opened && c.player!=null && c.player.currentScreenHandler instanceof GenericContainerScreenHandler)
            c.player.closeHandledScreen();
    }
}
