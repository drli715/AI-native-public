package org.ainative.gamer;

import adris.altoclef.tasksystem.Task;
import java.util.function.IntPredicate;
import net.minecraft.client.MinecraftClient;
import net.minecraft.entity.effect.StatusEffects;
import net.minecraft.entity.ItemEntity;
import net.minecraft.entity.EntityType;
import net.minecraft.registry.tag.FluidTags;
import net.minecraft.item.ItemStack;
import net.minecraft.item.Items;
import net.minecraft.network.packet.c2s.play.PlayerMoveC2SPacket;
import net.minecraft.potion.PotionUtil;
import net.minecraft.screen.slot.SlotActionType;
import net.minecraft.util.Hand;

/** Consume only a real resistance potion in the player's survival inventory. */
final class FireResistance extends Task {
    private boolean held,thrown;
    private int ticks;
    static boolean potion(ItemStack stack) {
        return (stack.isOf(Items.POTION)||stack.isOf(Items.SPLASH_POTION)) && PotionUtil.getPotionEffects(stack).stream()
                .anyMatch(e->e.getEffectType()==StatusEffects.FIRE_RESISTANCE);
    }
    static boolean needed(MinecraftClient c) {
        return !c.player.hasStatusEffect(StatusEffects.FIRE_RESISTANCE) && c.player.getInventory().main.stream().anyMatch(FireResistance::potion);
    }
    static Collect collectNearby(MinecraftClient c, IntPredicate canRetry) {
        var inv=c.player.getInventory();
        if(inv.main.stream().anyMatch(FireResistance::potion)) return null;
        var drops=c.world.getEntitiesByType(EntityType.ITEM,c.player.getBoundingBox().expand(10,4,10),
                e->e.isAlive() && canRetry.test(e.getId()) && potion(e.getStack()) && !c.world.getFluidState(e.getBlockPos()).isIn(FluidTags.LAVA));
        var nearest=drops.stream().min(java.util.Comparator.comparingDouble(c.player::squaredDistanceTo));
        if(nearest.isEmpty()) return null;
        if(inv.getEmptySlot()<0) {
            boolean freed=false;
            for(var s:c.player.playerScreenHandler.slots) {
                var stack=s.getStack();
                if(s.inventory!=inv || !(stack.isOf(Items.GRAVEL) || stack.isOf(Items.QUARTZ) || stack.isOf(Items.LEATHER) ||
                        stack.isOf(Items.SOUL_SAND) || stack.isOf(Items.BLACKSTONE))) continue;
                c.interactionManager.clickSlot(0,s.id,1,SlotActionType.THROW,c.player);
                freed=true;break;
            }
            if(!freed) return null;
        }
        return new Collect(nearest.get());
    }
    static final class Collect extends Task {
        private final ItemEntity drop;
        private int ticks;
        Collect(ItemEntity drop) {this.drop=drop;}
        int entityId() { return drop.getId(); }
        @Override protected void onStart() {ticks=0;}
        @Override protected Task onTick() {ticks++;return new FountainCover.StandAt(drop.getBlockPos());}
        @Override public boolean isFinished() {return ticks>120 || !drop.isAlive();}
        @Override protected void onStop(Task next) {}
        @Override protected boolean isEqual(Task other) {return other instanceof Collect c && drop==c.drop;}
        @Override protected String toDebugString() {return "Pick up bartered fire resistance";}
    }
    @Override protected void onStart() {ticks=0;held=false;thrown=false;}
    @Override public boolean isFinished() {
        var c=MinecraftClient.getInstance();
        return c.player==null || !needed(c) || ticks>=60 || thrown;
    }
    @Override protected Task onTick() {
        ticks++;
        var c=MinecraftClient.getInstance();
        if(c.currentScreen!=null || c.player==null || (c.player.isUsingItem()&&!held)) return null;
        var inv=c.player.getInventory();
        if(!potion(c.player.getMainHandStack())) {
            for(var slot:c.player.playerScreenHandler.slots) if(slot.inventory==inv && potion(slot.getStack())) {
                if(slot.getIndex()<9) inv.selectedSlot=slot.getIndex();
                else c.interactionManager.clickSlot(0,slot.id,inv.selectedSlot,SlotActionType.SWAP,c.player);
                break;
            }
            return null;
        }
        if(c.player.getMainHandStack().isOf(Items.SPLASH_POTION)) {
            c.player.setPitch(89);
            c.getNetworkHandler().sendPacket(new PlayerMoveC2SPacket.LookAndOnGround(c.player.getYaw(),89,c.player.isOnGround()));
            c.interactionManager.interactItem(c.player,Hand.MAIN_HAND);thrown=true;
        } else if(!c.player.isUsingItem()) {
            c.options.useKey.setPressed(true);held=true;c.interactionManager.interactItem(c.player,Hand.MAIN_HAND);
        }
        return null;
    }
    @Override protected void onStop(Task next) {
        var c=MinecraftClient.getInstance();
        if(held) {
            c.options.useKey.setPressed(false);
            if(c.player!=null && c.interactionManager!=null && c.player.isUsingItem() && potion(c.player.getActiveItem()))
                c.interactionManager.stopUsingItem(c.player);
        }
    }
    @Override protected boolean isEqual(Task other) {return other instanceof FireResistance;}
    @Override protected String toDebugString() {return "Use acquired fire resistance";}
}
