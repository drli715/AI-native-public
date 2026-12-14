package org.ainative.gamer;

import adris.altoclef.tasks.movement.GetToYTask;
import adris.altoclef.tasks.resources.CollectFoodTask;
import adris.altoclef.tasks.resources.SatisfyMiningRequirementTask;
import adris.altoclef.tasksystem.Task;
import adris.altoclef.util.MiningRequirement;
import adris.altoclef.util.helpers.StorageHelper;
import java.util.Comparator;
import java.util.Map;
import net.minecraft.client.MinecraftClient;
import net.minecraft.entity.EquipmentSlot;
import net.minecraft.entity.player.PlayerInventory;
import net.minecraft.item.Item;
import net.minecraft.item.Items;
import net.minecraft.registry.Registries;
import net.minecraft.world.Heightmap;
import net.minecraft.block.Blocks;
import net.minecraft.util.math.BlockPos;

/** Refit at the already opened stronghold if a previous retrieval trip also ended in death. */
final class RecoverySupplies {
    static final int END_FOOD_MINIMUM = 72;
    static final int END_FOOD_TARGET = 96;
    private static final int[][] SURFACE_DIRECTIONS = {{1,0},{1,1},{0,1},{-1,1},{-1,0},{-1,-1},{0,-1},{1,-1}};
    private static final Map<Item, Item> COOKED = Map.of(Items.BEEF, Items.COOKED_BEEF, Items.PORKCHOP, Items.COOKED_PORKCHOP,
            Items.MUTTON, Items.COOKED_MUTTON, Items.CHICKEN, Items.COOKED_CHICKEN, Items.RABBIT, Items.COOKED_RABBIT);

    static Task prepareFood(PlayerInventory inventory) {
        var meal = COOKED.entrySet().stream().filter(entry -> inventory.count(entry.getKey()) >= 2)
                .max(Comparator.comparingInt(entry -> inventory.count(entry.getKey()) * entry.getValue().getFoodComponent().getHunger()));
        if (meal.isEmpty()) return new CollectFoodTask(END_FOOD_TARGET);
        var recipe = meal.get();
        return RangedSupplies.collect(Registries.ITEM.getId(recipe.getValue()).getPath(),
                inventory.count(recipe.getValue()) + inventory.count(recipe.getKey()));
    }
    static boolean canMakeStonePickaxe(PlayerInventory inventory) {
        int stone = inventory.count(Items.COBBLESTONE) + inventory.count(Items.COBBLED_DEEPSLATE) + inventory.count(Items.BLACKSTONE);
        int planks = (inventory.count(Items.CRAFTING_TABLE) == 0 ? 4 : 0) + (inventory.count(Items.STICK) < 2 ? 2 : 0);
        return stone >= 3 && plankWorth(inventory) >= planks;
    }
    private static int plankWorth(PlayerInventory inventory) {
        return inventory.main.stream().mapToInt(stack -> {
            if (stack.isIn(net.minecraft.registry.tag.ItemTags.LOGS)) return 4 * stack.getCount();
            return stack.isIn(net.minecraft.registry.tag.ItemTags.PLANKS) ? stack.getCount() : 0;
        }).sum();
    }

    static Task bridge(MinecraftClient c) {
        // Gravel is commonly exposed in deep strongholds. It can support a pillar on the obsidian platform.
        var feet=c.player.getBlockPos();
        double nearest=Double.POSITIVE_INFINITY;
        String material="dirt";
        for(var p:BlockPos.iterate(feet.add(-16,-9,-16),feet.add(16,9,16))) {
            if(!c.world.isChunkLoaded(p)) continue;
            var block=c.world.getBlockState(p).getBlock();
            if(block!=Blocks.DIRT && block!=Blocks.GRAVEL && block!=Blocks.SAND) continue;
            double distance=c.player.squaredDistanceTo(net.minecraft.util.math.Vec3d.ofCenter(p));
            if(distance<nearest) {
                nearest=distance;
                material=block==Blocks.GRAVEL?"gravel":block==Blocks.SAND?"sand":"dirt";
            }
        }
        return RangedSupplies.collect(material,24);
    }
    static Task next(MinecraftClient c) {
        var player=c.player;
        var inventory=player.getInventory();
        int surface=Math.max(c.world.getSeaLevel(),c.world.getTopY(Heightmap.Type.WORLD_SURFACE,
                player.getBlockX(),player.getBlockZ()));
        boolean needsImmediateFood = player.getHungerManager().getFoodLevel() < 10
                && StorageHelper.calculateInventoryFoodScore() < 12;
        if(inventory.count(Items.IRON_PICKAXE)+inventory.count(Items.DIAMOND_PICKAXE)==0) {
            boolean hasStone = inventory.count(Items.STONE_PICKAXE) > 0;
            if (player.getBlockY() < surface - 16 && (!hasStone || needsImmediateFood)) return leaveCave(c, surface);
            if (!hasStone) {
                if (inventory.count(Items.WOODEN_PICKAXE) > 0) return new SatisfyMiningRequirementTask(MiningRequirement.STONE);
                if (plankWorth(inventory) < 9) return RangedSupplies.collect("log", 3);
                return RangedSupplies.collect("wooden_pickaxe", 1);
            }
            if (needsImmediateFood) return new CollectFoodTask(16);
            return RangedSupplies.collect("iron_pickaxe",1);
        }
        if (needsImmediateFood) return new CollectFoodTask(16);
        if (inventory.count(Items.IRON_SWORD)+inventory.count(Items.DIAMOND_SWORD)==0) return RangedSupplies.collect("iron_sword",1);
        if(inventory.count(Items.SHIELD)==0) return RangedSupplies.collect("shield",1);
        if(player.getEquippedStack(EquipmentSlot.CHEST).isEmpty() && inventory.count(Items.IRON_CHESTPLATE)==0)
            return RangedSupplies.collect("iron_chestplate",1);
        if(player.getEquippedStack(EquipmentSlot.LEGS).isEmpty() && inventory.count(Items.IRON_LEGGINGS)==0)
            return RangedSupplies.collect("iron_leggings",1);
        if(player.getEquippedStack(EquipmentSlot.HEAD).isEmpty() && inventory.count(Items.IRON_HELMET)==0)
            return RangedSupplies.collect("iron_helmet",1);
        if(player.getEquippedStack(EquipmentSlot.FEET).isEmpty() && inventory.count(Items.IRON_BOOTS)==0)
            return RangedSupplies.collect("iron_boots",1);
        if(StorageHelper.calculateInventoryFoodScore()<END_FOOD_MINIMUM) return prepareFood(inventory);
        if(inventory.count(Items.WATER_BUCKET)==0) return RangedSupplies.collect("water_bucket",1);
        if(inventory.count(Items.BOW)==0) return RangedSupplies.collect("bow",1);
        if(RangedSupplies.arrows(inventory)<96) return RangedSupplies.collect("arrow",96);
        if (plankWorth(inventory) < 8) return RangedSupplies.collect("log", 2);
        return null;
    }

    private static Task leaveCave(MinecraftClient c, int surface) {
        var lastDeath = c.player.getLastDeathPos().filter(pos -> pos.getDimension() == c.world.getRegistryKey());
        if (lastDeath.isEmpty()) return new GetToYTask(surface);
        BlockPos death = lastDeath.get().getPos();
        BlockPos feet = c.player.getBlockPos();
        BlockPos best = null;
        double bestScore = Double.POSITIVE_INFINITY;
        for (int radius : new int[]{16, 28, 40}) for (int[] direction : SURFACE_DIRECTIONS) {
            int x = feet.getX() + radius * direction[0], z = feet.getZ() + radius * direction[1];
            if (!c.world.isChunkLoaded(x >> 4, z >> 4) || Math.hypot(x - death.getX(), z - death.getZ()) < 25) continue;
            int y = c.world.getTopY(Heightmap.Type.MOTION_BLOCKING_NO_LEAVES, x, z);
            var target = new BlockPos(x, y, z);
            if (y < c.world.getSeaLevel() - 2 || !EndWaypoints.standingSpace(c, target)) continue;
            double score = Math.hypot(x - feet.getX(), z - feet.getZ()) + Math.abs(y - surface);
            if (score < bestScore) { best = target; bestScore = score; }
        }
        return best != null ? new FountainCover.StandAt(best) : new GetToYTask(surface);
    }
}
