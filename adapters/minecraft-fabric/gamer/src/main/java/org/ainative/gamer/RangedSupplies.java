package org.ainative.gamer;

import adris.altoclef.TaskCatalogue;
import adris.altoclef.BotBehaviour;
import adris.altoclef.tasks.construction.DestroyBlockTask;
import net.minecraft.item.Item;
import net.minecraft.item.Items;
import net.minecraft.entity.player.PlayerInventory;
import net.minecraft.util.math.BlockPos;
import adris.altoclef.tasks.ResourceTask;
import adris.altoclef.tasksystem.Task;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;

/** Select the game-neutral String overload from the pinned upstream intermediary release. */
final class RangedSupplies {
    private static final MethodHandle GET;
    private static final MethodHandle PROTECT;
    private static final MethodHandle BREAK;
    private static final MethodHandle PLACE;
    static {
        try {
            GET=MethodHandles.publicLookup().findStatic(TaskCatalogue.class,"getItemTask",
                    MethodType.methodType(ResourceTask.class,String.class,int.class));
            PROTECT=MethodHandles.publicLookup().findVirtual(BotBehaviour.class,"addProtectedItems",
                    MethodType.methodType(void.class,Item[].class)).asFixedArity();
            BREAK=MethodHandles.publicLookup().findConstructor(DestroyBlockTask.class,MethodType.methodType(void.class,BlockPos.class));
            PLACE=MethodHandles.publicLookup().findConstructor(adris.altoclef.tasks.construction.PlaceBlockTask.class,
                    MethodType.methodType(void.class,BlockPos.class,net.minecraft.block.Block[].class)).asFixedArity();
        } catch(ReflectiveOperationException e) {throw new ExceptionInInitializerError(e);}
    }
    static void protect(BotBehaviour behaviour) {
        try {PROTECT.invokeExact(behaviour,new Item[]{Items.BOW,Items.ARROW,Items.SPECTRAL_ARROW,Items.TIPPED_ARROW,Items.GOLD_INGOT,Items.POTION,Items.SPLASH_POTION,
                Items.ENDER_PEARL,Items.ENDER_EYE,Items.BLAZE_ROD,Items.BLAZE_POWDER,Items.CARVED_PUMPKIN,Items.CHEST,
                Items.STONE_SWORD,Items.IRON_SWORD,Items.DIAMOND_SWORD,Items.SHIELD,Items.WATER_BUCKET});}
        catch(RuntimeException | Error e) {throw e;}
        catch(Throwable e) {throw new IllegalStateException("Cannot protect the ranged equipment",e);}
    }
    static int arrows(PlayerInventory inventory) {
        return inventory.count(Items.ARROW)+inventory.count(Items.SPECTRAL_ARROW)+inventory.count(Items.TIPPED_ARROW);
    }
    static Task collect(String item,int count) {
        try {return (ResourceTask)GET.invokeExact(item,count);}
        catch(RuntimeException | Error e) {throw e;}
        catch(Throwable e) {throw new IllegalStateException("Cannot request survival supplies",e);}
    }
    static Task breakBlock(BlockPos observed) {
        try {return (DestroyBlockTask)BREAK.invokeExact(observed);}
        catch(RuntimeException | Error e) {throw e;}
        catch(Throwable e) {throw new IllegalStateException("Cannot remove portal room spawner",e);}
    }
    static Task placeEndStone(BlockPos target) {
        try {return (adris.altoclef.tasks.construction.PlaceBlockTask)PLACE.invokeExact(target,new net.minecraft.block.Block[]{net.minecraft.block.Blocks.END_STONE});}
        catch(RuntimeException | Error e) {throw e;}
        catch(Throwable e) {throw new IllegalStateException("Cannot place the archery cover",e);}
    }
}
