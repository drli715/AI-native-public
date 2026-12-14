package org.ainative.minecraft;

import net.minecraft.server.network.ServerPlayerEntity;
import net.minecraft.util.Identifier;
import net.minecraft.world.World;

/** Lifetime advancement and fight facts are distinct from a credits return witnessed in this session. */
record GameProgress(boolean available, boolean player_killed_dragon, boolean world_dragon_defeated,
                    boolean victory, boolean credits_returned_this_session) {
    private static final Identifier KILL = new Identifier("minecraft", "end/kill_dragon");

    static GameProgress read(ServerPlayerEntity player, boolean returned) {
        var server = player.getServer();
        var advancement = server.getAdvancementLoader().get(KILL);
        var end = server.getWorld(World.END);
        var fight = end == null ? null : end.getEnderDragonFight();
        boolean available = advancement != null && fight != null;
        boolean killed = advancement != null && player.getAdvancementTracker().getProgress(advancement).isDone();
        boolean defeated = fight != null && fight.hasPreviouslyKilled();
        return new GameProgress(available, killed, defeated, available && killed && defeated, returned);
    }
}
