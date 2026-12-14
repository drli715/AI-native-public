package org.ainative.minecraft;

import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import net.minecraft.client.MinecraftClient;
import net.minecraft.client.gui.screen.ChatScreen;
import net.minecraft.client.gui.screen.CreditsScreen;
import net.minecraft.client.gui.screen.DeathScreen;
import net.minecraft.client.gui.screen.GameMenuScreen;
import net.minecraft.client.gui.screen.Screen;
import net.minecraft.client.gui.screen.ingame.CreativeInventoryScreen;
import net.minecraft.client.gui.screen.ingame.HandledScreen;
import net.minecraft.entity.player.PlayerInventory;
import net.minecraft.item.ItemStack;
import net.minecraft.registry.Registries;
import net.minecraft.screen.slot.Slot;
import net.minecraft.util.hit.BlockHitResult;
import net.minecraft.util.hit.EntityHitResult;
import net.minecraft.util.hit.HitResult;
import net.minecraft.util.math.BlockPos;

final class ClientSamples {
    record Target(String kind, List<Integer> pos, String face, String id, String reason) {}
    record Item(String area, int index, String id, int count) {}
    record ScreenSlot(int slot, String area, int index, Item item) {}

    static List<Integer> coordinates(BlockPos pos) {
        return List.of(pos.getX(), pos.getY(), pos.getZ());
    }

    static Target target(MinecraftClient client) {
        HitResult hit = client.crosshairTarget;
        if (hit == null) return new Target("unavailable", null, null, null, "target_not_ready");
        if (hit.getType() == HitResult.Type.BLOCK && hit instanceof BlockHitResult block) {
            BlockPos pos = block.getBlockPos();
            if (!client.world.isChunkLoaded(pos)) {
                return new Target("unavailable", null, null, null, "chunk_unloaded");
            }
            String id = Registries.BLOCK.getId(client.world.getBlockState(pos).getBlock()).toString();
            return new Target("block", coordinates(pos), block.getSide().asString(), id, null);
        }
        if (hit instanceof EntityHitResult entity) {
            String id = Registries.ENTITY_TYPE.getId(entity.getEntity().getType()).toString();
            return new Target("entity", null, null, id, null);
        }
        return new Target("miss", null, null, null, null);
    }

    static Item item(String area, int index, ItemStack stack) {
        return new Item(area, index, Registries.ITEM.getId(stack.getItem()).toString(), stack.getCount());
    }

    static Map<String, ?> screen(MinecraftClient client) {
        Screen screen = client.currentScreen;
        if (!(screen instanceof HandledScreen<?> handled)) {
            String kind = screen == null ? "closed" : screen instanceof ChatScreen ? "chat"
                    : screen instanceof GameMenuScreen ? "pause" : screen instanceof CreditsScreen ? "credits"
                    : screen instanceof DeathScreen ? "death" : "other";
            return Map.of("kind", kind);
        }
        var handler = handled.getScreenHandler();
        String kind = screen instanceof CreativeInventoryScreen ? "creative_inventory"
                : handler == client.player.playerScreenHandler ? "inventory"
                : Registries.SCREEN_HANDLER.getId(handler.getType()).toString();
        List<ScreenSlot> slots = new ArrayList<>();
        PlayerInventory inventory = client.player.getInventory();
        for (Slot slot : handler.slots) {
            String area = slot.inventory == inventory ? "player" : "container";
            int index = slot.getIndex();
            ItemStack stack = slot.getStack();
            slots.add(new ScreenSlot(slot.id, area, index, stack.isEmpty() ? null : item(area, index, stack)));
        }
        var cursor=handler.getCursorStack();
        return Map.of("kind", kind, "sync_id", handler.syncId, "slots", List.copyOf(slots),
                "cursor",cursor.isEmpty()?Map.of():Map.of("id",Registries.ITEM.getId(cursor.getItem()).toString(),"count",cursor.getCount()));
    }
}
