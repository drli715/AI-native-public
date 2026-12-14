package org.ainative.minecraft;

import java.util.Map;
import java.util.UUID;
import net.fabricmc.api.ClientModInitializer;
import net.fabricmc.fabric.api.client.event.lifecycle.v1.ClientLifecycleEvents;
import net.fabricmc.fabric.api.client.event.lifecycle.v1.ClientTickEvents;
import net.fabricmc.fabric.api.client.networking.v1.ClientPlayConnectionEvents;
import net.fabricmc.fabric.api.event.lifecycle.v1.ServerTickEvents;
import net.fabricmc.fabric.api.client.screen.v1.ScreenEvents;
import net.fabricmc.fabric.api.entity.event.v1.ServerPlayerEvents;
import net.minecraft.client.gui.screen.CreditsScreen;
import net.minecraft.world.World;
import net.minecraft.client.MinecraftClient;
import net.minecraft.client.network.ClientPlayerEntity;
import net.minecraft.client.world.ClientWorld;
import net.minecraft.server.MinecraftServer;
import net.minecraft.server.integrated.IntegratedServer;
import net.minecraft.text.Text;
import net.minecraft.util.math.BlockPos;

public final class ObservationMod implements ClientModInitializer {
    record Aim(UUID player, String dim, long binding, long ref, BlockPos pos, double reach) {}
    private volatile Session active;

    @Override
    public void onInitializeClient() {
        if (Boolean.getBoolean("native.observation.disabled")) return;
        ClientTickEvents.END_CLIENT_TICK.register(this::clientTick);
        ServerTickEvents.END_SERVER_TICK.register(this::serverTick);
        ClientPlayConnectionEvents.DISCONNECT.register((handler, client) -> end());
        ClientLifecycleEvents.CLIENT_STOPPING.register(client -> end());
        ScreenEvents.AFTER_INIT.register((client, screen, width, height) -> {
            Session session = active;
            if (session != null && screen instanceof CreditsScreen && client.world != null &&
                    client.world.getRegistryKey()==World.END) session.sawCredits = true;
        });
        ServerPlayerEvents.AFTER_RESPAWN.register((oldPlayer,newPlayer,alive) -> {
            Session session=active;
            if (session!=null && alive && session.host==newPlayer.getServer() && !session.host.isRemote() &&
                    oldPlayer.getUuid().equals(session.localId) && oldPlayer.getWorld().getRegistryKey()==World.END &&
                    newPlayer.getWorld().getRegistryKey()==World.OVERWORLD) {
                if(session.sawCredits && GameProgress.read(newPlayer,false).victory()) session.nativeEndReturn=true;
                session.sawCredits=false;
            }
        });
    }

    private void end() {
        Session previous = active;
        active = null;
        if (previous != null) {
            if (previous.control != null) previous.control.close();
            previous.file.close();
        }
    }

    private void clientTick(MinecraftClient client) {
        IntegratedServer server = client.getServer();
        if (server == null || !client.isInSingleplayer() || server.isRemote()) {
            end();
            return;
        }
        if (active != null && active.host != server) end();
        if (active == null) {
            if (client.player == null || client.world == null || client.getNetworkHandler() == null) return;
            var root = client.runDirectory.toPath().resolve("native-agent");
            active = new Session(server, new ObservationFile(root.resolve("observations")), root);
        }
        Session session = active;
        if (session.file.failed()) {
            if (session.control != null) session.control.close();
            if (!session.warned) {
                client.inGameHud.getChatHud().addMessage(Text.literal("Native Observation：写入失败，本次录制已停止。"));
                session.warned = true;
            }
            return;
        }
        long start = System.nanoTime();
        session.sampleClient(client);
        session.file.clientTime.record(System.nanoTime() - start);
    }

    private void serverTick(MinecraftServer server) {
        Session session = active;
        if (session == null || session.host != server || session.host.isRemote() || session.file.failed()) return;
        long start = System.nanoTime();
        session.server.tick(server, session.aim, session.nativeEndReturn, session.control);
        session.file.serverTime.record(System.nanoTime() - start);
    }

    private static final class Session {
        final IntegratedServer host;
        final ObservationFile file;
        final ObservationFile.Source clientSource;
        final ServerSamples server;
        final ActionControl control;
        volatile boolean sawCredits;
        volatile boolean nativeEndReturn;
        volatile UUID localId;
        volatile Aim aim;
        private ClientPlayerEntity player;
        private ClientWorld world;
        private ClientSamples.Target target;
        private Map<String, ?> screen;
        private long targetRef;
        private long screenRef;
        private int entityId = -1;
        private long tick;
        private long binding;
        private boolean unavailable;
        private boolean warned;

        Session(IntegratedServer host, ObservationFile file, java.nio.file.Path root) {
            this.host = host;
            this.file = file;
            clientSource = file.new Source("client");
            server = new ServerSamples(file.new Source("server"));
            control = Boolean.getBoolean("native.observation.control") ?
                    new ActionControl(root.resolve("control"), file.sessionId()) : null;
        }

        void sampleClient(MinecraftClient mc) {
            String dim = mc.world == null ? "unknown" : mc.world.getRegistryKey().getValue().toString();
            boolean recovered = clientSource.begin(++tick, dim);
            if (mc.player == null || mc.world == null || mc.interactionManager == null) {
                aim = null;
                if (control != null) control.interrupt("player_not_ready");
                if (!unavailable || recovered) clientSource.add("unavailable", Map.of("reason", "player_not_ready"));
                unavailable = true;
                clientSource.submit();
                return;
            }
            boolean rebind = unavailable || player != mc.player || world != mc.world;
            if (rebind || recovered) {
                player = mc.player;
                localId = player.getUuid();
                world = mc.world;
                target = null;
                screen = null;
                binding++;
                if (control != null) control.interrupt("binding_changed");
                clientSource.add("baseline", Map.of("reason", recovered ? "gap" : "bind",
                        "binding", binding, "control", control != null));
            }
            unavailable = false;
            var next = ClientSamples.target(mc);
            int id = mc.crosshairTarget instanceof net.minecraft.util.hit.EntityHitResult hit ? hit.getEntity().getId() : -1;
            if (!next.equals(target) || id != entityId) {
                entityId = id;
                target = next;
                targetRef = clientSource.add("target", next);
            }
            var nextScreen = ClientSamples.screen(mc);
            if (!nextScreen.equals(screen)) {
                screen = nextScreen;
                screenRef=clientSource.add("screen", screen);
            }
            if (clientSource.submit()) {
                BlockPos pos = target.pos() == null ? null :
                        new BlockPos(target.pos().get(0), target.pos().get(1), target.pos().get(2));
                aim = new Aim(player.getUuid(), dim, binding, targetRef, pos, mc.interactionManager.getReachDistance());
                if (control != null) control.tick(mc, binding, tick, targetRef, screenRef);
            } else {
                aim = null;
                if (control != null) control.interrupt("observation_gap");
            }
        }
    }
}
