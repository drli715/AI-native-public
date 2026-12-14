package org.ainative.verification;

import java.nio.file.Files;
import java.nio.file.Path;
import java.util.UUID;
import java.util.concurrent.TimeUnit;
import net.fabricmc.fabric.api.client.event.lifecycle.v1.ClientTickEvents;
import net.fabricmc.fabric.api.entity.event.v1.ServerPlayerEvents;
import net.fabricmc.fabric.api.event.lifecycle.v1.ServerTickEvents;
import net.minecraft.client.MinecraftClient;
import net.minecraft.client.gui.screen.AccessibilityOnboardingScreen;
import net.minecraft.client.gui.screen.Screen;
import net.minecraft.client.gui.screen.TitleScreen;
import net.minecraft.entity.boss.dragon.EnderDragonEntity;
import net.minecraft.util.Identifier;
import net.minecraft.world.World;

/** Runs the normal Gamer entry point and observes the integrated server without modifying its state. */
final class NaturalGamerRun {
    private static final Identifier KILL_DRAGON = new Identifier("minecraft", "end/kill_dragon");
    private final boolean resume;
    private final Path stopFile;
    private final long maximumNanos;
    private volatile UUID creditedReturn;
    private long startedAt;
    private boolean started;
    private boolean finished;
    private int clientTicks;
    private int returnTicks;
    private Screen waitingScreen;

    NaturalGamerRun(Path directory, boolean resume) {
        this.resume = resume;
        stopFile = directory.resolve(".mc-gamer-stop");
        long seconds = Long.getLong("mc.gamer.verifySeconds", 0);
        if (seconds < 0) throw new IllegalArgumentException("mc.gamer.verifySeconds must be nonnegative");
        maximumNanos = TimeUnit.SECONDS.toNanos(seconds);
    }

    void register() {
        String entry = resume ? "mc.gamer.resume" : "mc.gamer.newWorld";
        String other = resume ? "mc.gamer.newWorld" : "mc.gamer.resume";
        if (Boolean.getBoolean(other)) throw new IllegalArgumentException("Conflicting Gamer startup property: " + other);
        System.setProperty(entry, "true");
        System.out.println("GAMER_NATURAL configured=" + (resume ? "resume" : "fresh"));
        ClientTickEvents.END_CLIENT_TICK.register(this::clientTick);
        ServerPlayerEvents.AFTER_RESPAWN.register((oldPlayer, newPlayer, alive) -> {
            var server = newPlayer.getServer();
            if (!alive || server.isRemote() || oldPlayer.getWorld().getRegistryKey() != World.END
                    || newPlayer.getWorld().getRegistryKey() != World.OVERWORLD) return;
            var advancement = server.getAdvancementLoader().get(KILL_DRAGON);
            var fight = oldPlayer.getServerWorld().getEnderDragonFight();
            if (advancement != null && fight != null && fight.hasPreviouslyKilled()
                    && newPlayer.getAdvancementTracker().getProgress(advancement).isDone()) {
                creditedReturn = newPlayer.getUuid();
            }
        });
        ServerTickEvents.END_SERVER_TICK.register(server -> {
            if (server.isRemote() || server.getTicks() % 200 != 0) return;
            var end = server.getWorld(World.END);
            if (end == null || end.getEnderDragonFight() == null || end.getPlayers().isEmpty()) return;
            var fight = end.getEnderDragonFight();
            var dragon = fight.getDragonUuid() == null ? null : end.getEntity(fight.getDragonUuid());
            if (dragon instanceof EnderDragonEntity boss) {
                System.out.printf("GAMER_NATURAL tick=%d dragon_health=%.1f crystals=%d phase=%s%n",
                        server.getTicks(), boss.getHealth(), fight.getAliveEndCrystals(), boss.getPhaseManager().getCurrent().getType());
            }
        });
    }

    private void clientTick(MinecraftClient client) {
        if (finished) return;
        if (++clientTicks % 20 == 0 && Files.isRegularFile(stopFile)) {
            stop(client, "requested");
            return;
        }
        if (!started && waitingScreen != client.currentScreen) {
            waitingScreen = client.currentScreen;
            if (waitingScreen != null) System.out.println("GAMER_NATURAL waiting_screen=" + waitingScreen.getClass().getName());
        }
        if (!started && client.currentScreen instanceof AccessibilityOnboardingScreen && client.getOverlay() == null) {
            client.options.onboardAccessibility = false;
            client.options.write();
            client.setScreen(new TitleScreen());
            return;
        }
        if (!started && client.getServer() != null && client.world != null && client.player != null) {
            startedAt = System.nanoTime();
            started = true;
            System.out.println("GAMER_NATURAL entered=" + (resume ? "resume" : "fresh"));
            return;
        }
        if (!started) return;
        if (maximumNanos > 0 && System.nanoTime() - startedAt >= maximumNanos) {
            stop(client, "time_limit");
            return;
        }
        if (client.world == null || client.player == null || client.getServer() == null) return;
        boolean returned = client.world.getRegistryKey() == World.OVERWORLD && client.player.isAlive()
                && client.player.getUuid().equals(creditedReturn);
        returnTicks = returned ? returnTicks + 1 : 0;
        if (returnTicks >= 60) stop(client, "returned");
    }

    private void stop(MinecraftClient client, String reason) {
        finished = true;
        System.out.println("GAMER_NATURAL stopping=" + reason);
        client.scheduleStop();
    }
}
