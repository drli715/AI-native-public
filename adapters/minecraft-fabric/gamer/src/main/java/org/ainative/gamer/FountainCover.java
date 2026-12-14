package org.ainative.gamer;

import adris.altoclef.AltoClef;
import adris.altoclef.tasks.movement.CustomBaritoneGoalTask;
import adris.altoclef.tasks.movement.GetToXZTask;
import adris.altoclef.tasks.resources.CollectObsidianTask;
import adris.altoclef.tasksystem.Task;
import baritone.api.pathing.goals.Goal;
import baritone.api.pathing.goals.GoalBlock;
import net.minecraft.block.Blocks;
import net.minecraft.client.MinecraftClient;
import net.minecraft.item.Item;
import net.minecraft.item.Items;
import net.minecraft.screen.slot.SlotActionType;
import net.minecraft.util.Hand;
import net.minecraft.util.hit.BlockHitResult;
import net.minecraft.util.hit.HitResult;
import net.minecraft.util.math.BlockPos;
import net.minecraft.util.math.Direction;
import net.minecraft.util.math.Vec3d;
import net.minecraft.world.RaycastContext;
import net.minecraft.world.World;

/** Builds the bed shield with two ordinary face-verified placements, even when the site overhangs. */
final class FountainCover extends Task {
    private BlockPos cap;
    private int attempts;
    private int cooldown;
    private final Task approach=new GetToXZTask(0,0);
    private final Task mine=new CollectObsidianTask(1);
    private final DragonBreath breath = new DragonBreath();
    private static final int[][] VIEWS={{1,1,-3},{-1,1,-3},{2,1,-2},{-2,1,-2},{0,1,-3}};

    @Override protected void onStart() { cap=null; attempts=0; cooldown=0; }
    @Override protected void onStop(Task next) {}
    @Override protected boolean isEqual(Task other) { return other instanceof FountainCover; }
    @Override protected String toDebugString() { return "Prepare exit fountain shield"; }
    @Override public boolean isFinished() {
        var c=MinecraftClient.getInstance();
        return cap!=null && c.world!=null && c.world.getRegistryKey()==World.END &&
                c.world.getBlockState(cap.up().north()).isOf(Blocks.OBSIDIAN);
    }
    @Override protected Task onTick() {
        var c=MinecraftClient.getInstance();
        if(c.world==null || c.player==null || c.world.getRegistryKey()!=World.END) return null;
        if(!c.world.isChunkLoaded(0,0) || Math.hypot(c.player.getX(),c.player.getZ())>56) return approach;
        if(cap==null) {
            for(int y=c.world.getTopY()-1;y>=c.world.getBottomY();y--) {
                var pos=new BlockPos(0,y,0);
                if(c.world.getBlockState(pos).isOf(Blocks.BEDROCK)) {cap=pos;break;}
            }
            if(cap==null) return approach;
        }
        if(isFinished() || c.currentScreen!=null || c.player.isUsingItem()) return null;
        Task escape=breath.retreat(c);
        if(escape!=null) {setDebugState("Waiting outside the breath cloud");return escape;}
        if(DragonBreath.unsafe(c,cap)) return null;
        var inv=c.player.getInventory();
        if(inv.count(Items.OBSIDIAN)==0) return mine;
        if(cooldown>0) {cooldown--;return null;}
        BlockPos target=cap.up().north();
        if(tryPlace(c,target,Items.OBSIDIAN)) {setDebugState("Placing the shield");cooldown=4;return null;}
        if(c.world.getBlockState(target.down()).isReplaceable()) {
            for(Item item:new Item[]{Items.COBBLESTONE,Items.END_STONE,Items.NETHERRACK,Items.DIRT}) {
                if(inv.count(item)>0 && tryPlace(c,target.down(),item)) {setDebugState("Placing shield support");cooldown=4;return null;}
            }
        }
        int[] view=VIEWS[(attempts++/100)%VIEWS.length];
        return new StandAt(cap.add(view[0],view[1],view[2]));
    }

    static boolean tryPlace(MinecraftClient c,BlockPos target,Item item) {
        if(!c.world.getBlockState(target).isReplaceable()) return false;
        for(Direction face:Direction.values()) {
            BlockPos anchor=target.offset(face.getOpposite());
            var state=c.world.getBlockState(anchor);
            if(state.getCollisionShape(c.world,anchor).isEmpty()) continue;
            Vec3d aim=Vec3d.ofCenter(anchor).add(Vec3d.of(face.getVector()).multiply(.499));
            Vec3d delta=aim.subtract(c.player.getEyePos());
            if(delta.lengthSquared()>19.8) continue;
            BlockHitResult hit=c.world.raycast(new RaycastContext(c.player.getEyePos(),aim,
                    RaycastContext.ShapeType.OUTLINE,RaycastContext.FluidHandling.NONE,c.player));
            if(hit.getType()==HitResult.Type.BLOCK && hit.getBlockPos().equals(anchor) && hit.getSide()==face) {
                c.player.setYaw((float)Math.toDegrees(-Math.atan2(delta.x,delta.z)));
                c.player.setPitch((float)Math.toDegrees(-Math.atan2(delta.y,Math.hypot(delta.x,delta.z))));
                if(!c.player.getMainHandStack().isOf(item)) {
                    var inv=c.player.getInventory();
                    for(var slot:c.player.playerScreenHandler.slots) if(slot.inventory==inv && slot.getStack().isOf(item)) {
                        if(slot.getIndex()<9) inv.selectedSlot=slot.getIndex();
                        else c.interactionManager.clickSlot(0,slot.id,inv.selectedSlot,SlotActionType.SWAP,c.player);
                        return true;
                    }
                } else if(c.interactionManager.interactBlock(c.player,Hand.MAIN_HAND,hit).isAccepted()) {
                    c.player.swingHand(Hand.MAIN_HAND);
                    return true;
                }
            }
        }
        return false;
    }
    static final class StandAt extends CustomBaritoneGoalTask {
        private final BlockPos pos;
        StandAt(BlockPos pos) {this.pos=pos;}
        @Override protected Goal newGoal(AltoClef mod) {return new GoalBlock(pos.getX(),pos.getY(),pos.getZ());}
        @Override protected boolean isEqual(Task other) {return other instanceof StandAt s && pos.equals(s.pos);}
        @Override protected String toDebugString() {return "Walk to "+pos.toShortString();}
    }
}
