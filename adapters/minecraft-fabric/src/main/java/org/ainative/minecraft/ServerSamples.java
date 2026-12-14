package org.ainative.minecraft;

import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import net.minecraft.entity.player.PlayerInventory;
import net.minecraft.item.ItemStack;
import net.minecraft.registry.Registries;
import net.minecraft.server.MinecraftServer;
import net.minecraft.server.network.ServerPlayerEntity;
import net.minecraft.server.world.ServerWorld;
import net.minecraft.util.math.BlockPos;
import net.minecraft.util.math.MathHelper;
import net.minecraft.util.math.Vec3d;

final class ServerSamples {
    private record Player(boolean alive, float health, int hunger, int selected) {}
    private record Position(double x, double y, double z, float yaw, float pitch) {}
    private static final class Watch {
        final BlockPos pos;
        long lastAimed;
        String state;
        Watch(BlockPos pos) { this.pos = pos; }
    }
    private final ObservationFile.Source out;
    private final LinkedHashMap<Long, Watch> watched = new LinkedHashMap<>(16, 0.75f, true);
    private ServerPlayerEntity player;
    private String dim;
    private long binding;
    private long tick;
    private String unavailable;
    private Player stats;
    private Position position;
    private List<ClientSamples.Item> inventory;
    private GameProgress progress;
    private boolean creditsReturned;

    ServerSamples(ObservationFile.Source out) { this.out = out; }

    void tick(MinecraftServer server, ObservationMod.Aim aim, boolean sawCredits, ActionControl control) {
        ServerPlayerEntity current = aim == null ? null : server.getPlayerManager().getPlayer(aim.player());
        String currentDim = current == null ? "unknown" : current.getWorld().getRegistryKey().getValue().toString();
        boolean recovery = out.begin(++tick, currentDim);
        boolean waitingForRespawn = current != null && player != null && current != player && binding == aim.binding();
        if (current == null || !currentDim.equals(aim.dim()) || waitingForRespawn) {
            String reason = current == null ? "player_not_ready"
                    : waitingForRespawn ? "awaiting_client_respawn" : "dimension_mismatch";
            if (recovery || !reason.equals(unavailable)) out.add("unavailable", Map.of("reason", reason));
            unavailable = reason;
            watched.clear();
            out.submit();
            return;
        }
        boolean baseline = recovery || current != player || !currentDim.equals(dim)
                || binding != aim.binding() || unavailable != null;
        if (baseline) {
            watched.clear();
            out.add("baseline", Map.of("reason", recovery ? "gap" : "bind"));
        }
        player = current;
        dim = currentDim;
        binding = aim.binding();
        unavailable = null;
        if (sawCredits && current.getWorld().getRegistryKey() == net.minecraft.world.World.OVERWORLD) creditsReturned = true;
        GameProgress nextProgress = GameProgress.read(player, creditsReturned);
        if (baseline || !nextProgress.equals(progress)) out.add("progress", nextProgress);
        progress = nextProgress;
        if (control != null) control.sampleServer(player, aim.binding(), tick, progress);
        PlayerInventory inv = player.getInventory();
        Player next = new Player(player.isAlive(), player.getHealth(), player.getHungerManager().getFoodLevel(),
                inv.selectedSlot);
        if (baseline || !next.equals(stats)) out.add("player", next);
        stats = next;
        if (baseline || tick % 4 == 0) {
            Position p = new Position(player.getX(), player.getY(), player.getZ(), player.getYaw(), player.getPitch());
            if (baseline || !p.equals(position)) out.add("position", p);
            position = p;
        }
        observeBlocks(aim);
        List<ClientSamples.Item> slots = new ArrayList<>();
        append(slots, "main", inv.main);
        append(slots, "armor", inv.armor);
        append(slots, "offhand", inv.offHand);
        if (baseline || !slots.equals(inventory)) {
            inventory = List.copyOf(slots);
            out.add("inventory", Map.of("slots", inventory));
        }
        out.submit();
    }

    private static void append(List<ClientSamples.Item> slots, String area, List<ItemStack> stacks) {
        for (int i = 0; i < stacks.size(); i++) {
            ItemStack stack = stacks.get(i);
            if (!stack.isEmpty()) slots.add(ClientSamples.item(area, i, stack));
        }
    }

    private void observeBlocks(ObservationMod.Aim aim) {
        if (aim.pos() != null) {
            watched.computeIfAbsent(aim.ref(), ignored -> new Watch(aim.pos())).lastAimed = tick;
            if (watched.size() > 16) watched.remove(watched.keySet().iterator().next());
        }
        var iter = watched.entrySet().iterator();
        ServerWorld world = player.getServerWorld();
        Vec3d eye = player.getEyePos();
        while (iter.hasNext()) {
            var entry = iter.next();
            Watch watch = entry.getValue();
            if (tick - watch.lastAimed > 40) {
                iter.remove();
                continue;
            }
            BlockPos pos = watch.pos;
            String reason = null;
            if (!withinReach(eye, pos, aim.reach())) reason = "out_of_reach";
            else if (!world.isChunkLoaded(pos)) reason = "chunk_unloaded";
            String state = reason == null ? Registries.BLOCK.getId(world.getBlockState(pos).getBlock()).toString() : reason;
            if (!state.equals(watch.state)) {
                out.add(reason == null ? "block" : "unavailable", Map.of("pos", ClientSamples.coordinates(pos),
                        "target_ref", entry.getKey(), reason == null ? "id" : "reason", state));
                watch.state = state;
            }
        }
    }

    private static boolean withinReach(Vec3d eye, BlockPos pos, double reach) {
        double x = MathHelper.clamp(eye.x, pos.getX(), pos.getX() + 1);
        double y = MathHelper.clamp(eye.y, pos.getY(), pos.getY() + 1);
        double z = MathHelper.clamp(eye.z, pos.getZ(), pos.getZ() + 1);
        return eye.squaredDistanceTo(x, y, z) <= reach * reach;
    }
}
