package org.ainative.gamer;

import java.util.HashMap;
import java.util.Map;
import org.ainative.strategy.modules.ExplorationProgress;
import net.minecraft.client.MinecraftClient;
import net.minecraft.item.Item;
import net.minecraft.item.ItemStack;
import net.minecraft.util.math.BlockPos;

/** Ignore slot shuffles and small movement loops; retain meaningful acquisition and explored sections. */
final class ProgressWatch {
    private final ExplorationProgress<Long, Item> progress = new ExplorationProgress<>(512, 3600);
    void reset(long tick) {progress.reset(tick);}
    boolean stalled(MinecraftClient c,long tick) {
        if(tick%20!=0) return false;
        Map<Item,Integer> next=new HashMap<>();
        var inventory=c.player.getInventory();
        for(int i=0;i<inventory.size();i++) count(next,inventory.getStack(i));
        var handler=c.player.currentScreenHandler;
        boolean smelting = false;
        if(handler!=null) {
            count(next,handler.getCursorStack());
            for(var slot:handler.slots) if(slot.inventory!=inventory) count(next,slot.getStack());
            smelting = handler instanceof net.minecraft.screen.AbstractFurnaceScreenHandler furnace && furnace.isBurning() &&
                    !furnace.getSlot(0).getStack().isEmpty() && furnace.getSlot(2).getStack().getCount()<64;
        }
        var p=c.player.getBlockPos();
        return progress.stalled(tick, BlockPos.asLong(p.getX()>>4,p.getY()>>4,p.getZ()>>4), next, smelting);
    }
    private static void count(Map<Item,Integer> output,ItemStack stack) {
        if(!stack.isEmpty()) output.merge(stack.getItem(),stack.getCount(),Integer::sum);
    }
}
