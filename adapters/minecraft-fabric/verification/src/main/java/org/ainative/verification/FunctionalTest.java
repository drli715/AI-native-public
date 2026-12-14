package org.ainative.verification;

import java.nio.file.Files;
import java.util.UUID;
import java.util.function.Consumer;
import net.fabricmc.api.ClientModInitializer;
import net.fabricmc.fabric.api.client.event.lifecycle.v1.ClientTickEvents;
import net.minecraft.block.Blocks;
import net.minecraft.block.EndPortalFrameBlock;
import net.minecraft.client.MinecraftClient;
import net.minecraft.client.gui.screen.TitleScreen;
import net.minecraft.client.gui.screen.CreditsScreen;
import net.minecraft.client.gui.screen.ChatScreen;
import net.minecraft.client.gui.screen.ingame.InventoryScreen;
import net.minecraft.entity.EntityType;
import net.minecraft.entity.boss.dragon.EnderDragonEntity;
import net.minecraft.entity.boss.dragon.EnderDragonPart;
import net.minecraft.entity.boss.dragon.phase.PhaseType;
import net.minecraft.entity.decoration.EndCrystalEntity;
import net.minecraft.entity.passive.CowEntity;
import net.minecraft.item.Item;
import net.minecraft.item.ItemStack;
import net.minecraft.item.Items;
import net.minecraft.registry.RegistryKeys;
import net.minecraft.resource.DataConfiguration;
import net.minecraft.screen.slot.SlotActionType;
import net.minecraft.server.network.ServerPlayerEntity;
import net.minecraft.server.integrated.IntegratedServer;
import net.minecraft.server.world.ServerWorld;
import net.minecraft.util.Hand;
import net.minecraft.util.Identifier;
import net.minecraft.text.Text;
import net.minecraft.util.hit.BlockHitResult;
import net.minecraft.util.hit.EntityHitResult;
import net.minecraft.util.math.BlockPos;
import net.minecraft.util.math.Box;
import net.minecraft.util.math.Direction;
import net.minecraft.util.math.Vec3d;
import net.minecraft.world.Difficulty;
import net.minecraft.world.GameMode;
import net.minecraft.world.GameRules;
import net.minecraft.world.World;
import net.minecraft.world.gen.GeneratorOptions;
import net.minecraft.world.gen.WorldPresets;
import net.minecraft.world.level.LevelInfo;

/** Fixed stimuli against a disposable survival world. Each oracle runs on the authoritative thread. */
public final class FunctionalTest implements ClientModInitializer {
    private static final int Y = 280;
    private static final BlockPos WORK = new BlockPos(0, Y + 1, 3);
    private final String worldName = "functional-" + UUID.randomUUID();
    private boolean started;
    private boolean finished;
    private int ticks;
    private CowEntity cow;
    private EndCrystalEntity crystal;
    private EnderDragonEntity dragon;
    private boolean sawCredits;
    private boolean awaitingAttack;

    @Override public void onInitializeClient() {
        if (Boolean.getBoolean("native.observation.functionalTest") && Files.isRegularFile(
                net.fabricmc.loader.api.FabricLoader.getInstance().getGameDir().resolve(".observation-test-instance"))) {
            ClientTickEvents.END_CLIENT_TICK.register(this::tick);
        }
    }

    private void tick(MinecraftClient c) {
        if (c.currentScreen instanceof TitleScreen && c.getOverlay() == null && c.player == null) {
            if (finished) { c.scheduleStop(); return; }
            if (!started) {
                started = true;
                c.options.pauseOnLostFocus = false;
                var rules = new GameRules();
                rules.get(GameRules.DO_MOB_SPAWNING).set(false, null);
                c.createIntegratedServerLoader().createAndStart(worldName,
                    new LevelInfo(worldName, GameMode.SURVIVAL, false, Difficulty.NORMAL, false, rules, DataConfiguration.SAFE_MODE),
                    new GeneratorOptions(42L,true,false),
                    r -> r.get(RegistryKeys.WORLD_PRESET).getOrThrow(WorldPresets.DEFAULT).createDimensionsRegistryHolder());
            }
            return;
        }
        if (!started || finished || c.player == null || c.world == null || c.getServer() == null ||
                !worldName.equals(c.getServer().getSaveProperties().getLevelName())) return;
        boolean publicEnding=Boolean.getBoolean("native.observation.publicEnding");
        if (c.currentScreen instanceof CreditsScreen credits) {
            sawCredits = true;
            if (!publicEnding) credits.close();
        }
        int t = ++ticks;
        if (publicEnding && t==1125 && !Files.exists(c.runDirectory.toPath().resolve(".public-attack-done"))) {
            if (!awaitingAttack) {
                awaitingAttack=true;
                c.gameRenderer.updateTargetedEntity(1);
                check("dragon_crosshair", c.crosshairTarget instanceof EntityHitResult hit &&
                        (hit.getEntity() instanceof EnderDragonPart || hit.getEntity() instanceof EnderDragonEntity));
                System.out.println("INTERFACE awaiting_public_attack");
            }
            ticks--;
            return;
        }
        if (Boolean.getBoolean("native.observation.interfaceTest")) {
            if (t==35) onServer(c,p -> {
                var w=p.getServerWorld();
                for(int x=-5;x<=5;x++) for(int z=-5;z<=8;z++)
                    w.setBlockState(new BlockPos(x,Y-1,z),Blocks.STONE.getDefaultState());
                w.setBlockState(WORK,Blocks.OAK_LOG.getDefaultState());
                w.setBlockState(WORK.south(),Blocks.STONE.getDefaultState());
                station(p);
                give(p,0,Items.DIAMOND_AXE); give(p,1,Items.OAK_PLANKS); give(p,2,Items.COOKED_BEEF);
                give(p,3,Items.IRON_SWORD); give(p,9,Items.IRON_CHESTPLATE); give(p,4,Items.BOW); give(p,10,Items.ARROW);
                p.getHungerManager().setFoodLevel(8);
                var cow=EntityType.COW.create(w); cow.setAiDisabled(true);
                cow.refreshPositionAndAngles(2.8,Y,.5,180,0); w.spawnEntity(cow);
                System.out.println("INTERFACE fixture_ready");
            });
            if(t%10==0 && Files.exists(c.runDirectory.toPath().resolve(".probe-kill"))) onServer(c,p -> {
                if(p.isAlive()) p.kill();
            });
            if(t%10==0 && (Files.exists(c.runDirectory.toPath().resolve(".probe-finish")) || t>=2400)) finish(c);
            return;
        }
        if (Boolean.getBoolean("native.observation.ioTest")) {
            if (t == 100) onServer(c,p -> check("server_after_io_error",p.isAlive()));
            if (t == 115) finish(c);
            return;
        }
        if (Boolean.getBoolean("native.observation.filterTest")) {
            filterTrial(c,t);
            return;
        }
        // Server setup and server oracles are distinct from the client stimuli.
        switch (t) {
            case 35 -> onServer(c, p -> {
                var w = p.getServer().getOverworld();
                for (int x = -4; x <= 4; x++) for (int z = -3; z <= 9; z++)
                    w.setBlockState(new BlockPos(x,Y-1,z), Blocks.STONE.getDefaultState());
                station(p); give(p,0,Items.OAK_LOG); give(p,1,Items.BLAZE_POWDER); give(p,2,Items.ENDER_PEARL);
                give(p,9,Items.IRON_CHESTPLATE); give(p,10,Items.SHIELD);
            });
            case 65 -> c.setScreen(new InventoryScreen(c.player));
            case 70 -> clickItem(c,Items.IRON_CHESTPLATE,SlotActionType.QUICK_MOVE);
            case 75 -> click(c,10,40,SlotActionType.SWAP);
            case 80 -> clickItem(c,Items.OAK_LOG,SlotActionType.PICKUP);
            case 83 -> click(c,1,0,SlotActionType.PICKUP);
            case 90 -> click(c,0,0,SlotActionType.QUICK_MOVE);
            case 100 -> clickItem(c,Items.BLAZE_POWDER,SlotActionType.PICKUP);
            case 103 -> click(c,1,0,SlotActionType.PICKUP);
            case 108 -> clickItem(c,Items.ENDER_PEARL,SlotActionType.PICKUP);
            case 111 -> click(c,2,0,SlotActionType.PICKUP);
            case 117 -> click(c,0,0,SlotActionType.QUICK_MOVE);
            case 125 -> onServer(c,p -> {
                check("craft_planks",p.getInventory().count(Items.OAK_PLANKS)==4 && p.getInventory().count(Items.OAK_LOG)==0);
                check("craft_eye",p.getInventory().count(Items.ENDER_EYE)==1 && p.getInventory().count(Items.ENDER_PEARL)==0);
                check("equip",p.getInventory().armor.get(2).isOf(Items.IRON_CHESTPLATE) && p.getOffHandStack().isOf(Items.SHIELD));
            });
            case 127 -> {
                for (var slot:c.player.currentScreenHandler.slots) if (slot.inventory==c.player.getInventory() && slot.getStack().isOf(Items.ENDER_EYE)) {
                    click(c,slot.id,0,SlotActionType.SWAP); break;
                }
            }
            case 130 -> c.player.closeHandledScreen();
            case 132 -> { select(c,0); c.interactionManager.interactItem(c.player,Hand.MAIN_HAND); }
            case 135 -> onServer(c,p -> check("throw_eye",p.getInventory().count(Items.ENDER_EYE)==0 &&
                !p.getServerWorld().getEntitiesByType(EntityType.EYE_OF_ENDER,p.getBoundingBox().expand(64),e->true).isEmpty()));
            case 136 -> onServer(c,p -> {
                p.getInventory().clear(); give(p,0,Items.RAW_IRON); give(p,1,Items.COAL);
                p.getWorld().setBlockState(WORK,Blocks.FURNACE.getDefaultState());
            });
            case 153 -> useBlock(c,WORK,Direction.NORTH);
            case 162 -> clickItem(c,Items.RAW_IRON,SlotActionType.QUICK_MOVE);
            case 172 -> clickItem(c,Items.COAL,SlotActionType.QUICK_MOVE);
            case 400 -> click(c,2,0,SlotActionType.QUICK_MOVE);
            case 411 -> onServer(c,p -> check("smelt_iron",p.getInventory().count(Items.IRON_INGOT)==1));
            case 415 -> c.player.closeHandledScreen();
            case 425 -> onServer(c,p -> {
                p.getInventory().clear(); give(p,0,Items.DIRT); give(p,1,Items.COOKED_BEEF); give(p,2,Items.IRON_SWORD);
                p.getHungerManager().setFoodLevel(8); p.getWorld().setBlockState(WORK,Blocks.STONE.getDefaultState());
            });
            case 445 -> { select(c,0); useBlock(c,WORK,Direction.NORTH); }
            case 456 -> onServer(c,p -> check("place",p.getWorld().getBlockState(WORK.north()).isOf(Blocks.DIRT)
                    && p.getInventory().count(Items.DIRT)==0));
            case 462 -> { select(c,1); c.player.setPitch(-80); c.options.useKey.setPressed(true); }
            case 510 -> c.options.useKey.setPressed(false);
            case 515 -> onServer(c,p -> {
                check("eat",p.getHungerManager().getFoodLevel()>=15 && p.getInventory().count(Items.COOKED_BEEF)==0);
                p.getWorld().setBlockState(WORK.north(),Blocks.AIR.getDefaultState());
                p.getWorld().setBlockState(WORK,Blocks.AIR.getDefaultState());
                station(p);
                cow=EntityType.COW.create(p.getServerWorld()); cow.setAiDisabled(true);
                cow.refreshPositionAndAngles(.5,Y,2.7,180,0); p.getWorld().spawnEntity(cow);
            });
            case 535 -> { select(c,2); c.player.setYaw(0); c.player.setPitch(9); }
            case 553 -> { if(c.crosshairTarget instanceof EntityHitResult hit) c.interactionManager.attackEntity(c.player,hit.getEntity()); }
            case 562 -> onServer(c,p -> check("melee",cow.getHealth()<cow.getMaxHealth()));
            case 572 -> onServer(c,p -> {
                cow.discard(); station(p); p.getInventory().clear(); give(p,0,Items.BOW); give(p,9,Items.ARROW);
                cow=EntityType.COW.create(p.getServerWorld()); cow.setAiDisabled(true);
                cow.refreshPositionAndAngles(.5,Y,7,180,0); p.getWorld().spawnEntity(cow);
            });
            case 593 -> { select(c,0); c.player.setPitch(3); c.options.useKey.setPressed(true); }
            case 625 -> c.options.useKey.setPressed(false);
            case 647 -> onServer(c,p -> check("bow",p.getInventory().count(Items.ARROW)==0 && cow.getHealth()<cow.getMaxHealth()));
            case 655 -> onServer(c,p -> {
                cow.discard(); station(p); p.getInventory().clear(); give(p,0,Items.FLINT_AND_STEEL);
                for(int x=-1;x<=2;x++) for(int y=-1;y<=3;y++) {
                    boolean edge=x==-1 || x==2 || y==-1 || y==3;
                    p.getWorld().setBlockState(new BlockPos(x,Y+y,3),edge?Blocks.OBSIDIAN.getDefaultState():Blocks.AIR.getDefaultState());
                }
            });
            case 677 -> { select(c,0); useBlock(c,new BlockPos(0,Y-1,3),Direction.UP); }
            case 690 -> onServer(c,p -> check("light_nether",p.getWorld().getBlockState(new BlockPos(0,Y,3)).isOf(Blocks.NETHER_PORTAL)));
            case 695 -> { c.player.setYaw(0); c.options.forwardKey.setPressed(true); }
            case 709 -> c.options.forwardKey.setPressed(false);
            case 850 -> onServer(c,p -> check("enter_nether",p.getWorld().getRegistryKey()==World.NETHER));
            case 860 -> onServer(c,p -> {
                station(p); var w=p.getServerWorld(); p.getInventory().clear(); give(p,0,Items.ENDER_EYE);
                for(int i=-1;i<=1;i++) {
                    frame(w,i,1,Direction.SOUTH,i!=0); frame(w,i,5,Direction.NORTH,true);
                    frame(w,-2,3+i,Direction.EAST,true); frame(w,2,3+i,Direction.WEST,true);
                    for(int z=2;z<=4;z++) w.setBlockState(new BlockPos(i,Y-1,z),Blocks.AIR.getDefaultState());
                }
                // Clear the previous station above the frame.
                for(int x=-1;x<=2;x++) for(int y=0;y<=3;y++) w.setBlockState(new BlockPos(x,Y+y,3),Blocks.AIR.getDefaultState());
            });
            case 890 -> { select(c,0); useBlock(c,new BlockPos(0,Y-1,1),Direction.UP); }
            case 904 -> onServer(c,p -> check("open_end",p.getWorld().getBlockState(new BlockPos(0,Y-1,3)).isOf(Blocks.END_PORTAL)
                    && p.getInventory().count(Items.ENDER_EYE)==0));
            case 910 -> { c.player.setYaw(0); c.options.forwardKey.setPressed(true); }
            case 932 -> c.options.forwardKey.setPressed(false);
            case 980 -> onServer(c,p -> check("enter_end",p.getWorld().getRegistryKey()==World.END));
            case 990 -> onServer(c,p -> {
                if(p.getWorld().getRegistryKey()!=World.END) return;
                var w=p.getServerWorld();
                w.setBlockState(new BlockPos(0,149,0),Blocks.OBSIDIAN.getDefaultState());
                p.teleport(w,.5,150,.5,0,1);
                p.getInventory().clear(); give(p,0,Items.BOW); give(p,9,Items.ARROW);
                crystal=EntityType.END_CRYSTAL.create(w);
                crystal.refreshPositionAndAngles(.5,150,15.5,0,0); w.spawnEntity(crystal);
            });
            case 1010 -> { select(c,0); c.player.setYaw(0); c.player.setPitch(1); c.options.useKey.setPressed(true); }
            case 1040 -> c.options.useKey.setPressed(false);
            case 1060 -> onServer(c,p -> check("crystal",crystal!=null && crystal.isRemoved() && p.getInventory().count(Items.ARROW)==0));
            case 1100 -> onServer(c,p -> {
                var w=p.getServerWorld(); var fight=w.getEnderDragonFight();
                if(fight==null || fight.getDragonUuid()==null || !(w.getEntity(fight.getDragonUuid()) instanceof EnderDragonEntity boss)) return;
                dragon=boss;
                // Arrange a one-hit terminal fixture for the native fight manager.
                // Removing healing sources and reducing HP are preconditions, never pass criteria.
                for(var e:w.getEntitiesByType(EntityType.END_CRYSTAL,new Box(-160,0,-160,160,320,160),e->true)) e.discard();
                boss.connectedCrystal=null;
                boss.setVelocity(Vec3d.ZERO);
                boss.getPhaseManager().setPhase(PhaseType.SITTING_SCANNING);
                boss.setHealth(1);
                p.getInventory().clear(); give(p,0,Items.DIAMOND_SWORD);
            });
            case 1110 -> onServer(c,p -> {
                if(dragon==null) return;
                dragon.setAiDisabled(true);
                dragon.getPhaseManager().setPhase(PhaseType.SITTING_SCANNING);
                Vec3d spot=torso(dragon).getPos().add(0,0,-1.75);
                var floor=BlockPos.ofFloored(spot).down();
                for(int x=-1;x<=1;x++) for(int z=-1;z<=1;z++)
                    p.getWorld().setBlockState(floor.add(x,0,z),Blocks.OBSIDIAN.getDefaultState());
                p.teleport(p.getServerWorld(),spot.x,floor.getY()+1,spot.z,0,0);
            });
            case 1122 -> onServer(c,p -> {
                if(dragon!=null) {
                    double d=torso(dragon).getBoundingBox().squaredMagnitude(p.getEyePos());
                    check("dragon_reach",d<=9 && dragon.getHealth()==1);
                    System.out.println("DRAGON server body="+torso(dragon).getPos()+" reachSquared="+d+" phase="+dragon.getPhaseManager().getCurrent().getType());
                }
            });
            case 1123, 1124 -> {
                for(var entity:c.world.getEntities()) if(entity instanceof EnderDragonEntity d && d.isAlive()) {
                    var delta=torso(d).getBoundingBox().getCenter().subtract(c.player.getEyePos());
                    if(t==1124) System.out.println("DRAGON client body="+torso(d).getPos()+" eye="+c.player.getEyePos());
                    c.player.setYaw((float)Math.toDegrees(-Math.atan2(delta.x,delta.z)));
                    c.player.setPitch((float)Math.toDegrees(-Math.atan2(delta.y, Math.hypot(delta.x,delta.z))));
                }
            }
            case 1125 -> {
                select(c,0);
                c.gameRenderer.updateTargetedEntity(1);
                boolean aimed=c.crosshairTarget instanceof EntityHitResult hit &&
                        (hit.getEntity() instanceof EnderDragonPart || hit.getEntity() instanceof EnderDragonEntity);
                if(!publicEnding) check("dragon_crosshair",aimed);
                if(aimed && !publicEnding) {
                    var target=((EntityHitResult)c.crosshairTarget).getEntity();
                    System.out.println("DRAGON client hit id="+target.getId()+" reachSquared="+target.getBoundingBox().squaredMagnitude(c.player.getEyePos()));
                    c.interactionManager.attackEntity(c.player,target);
                }
            }
            case 1135 -> onServer(c,p -> {
                check("dragon_hit",dragon!=null && dragon.getHealth()<=0);
                if(dragon!=null) System.out.println("DRAGON after hit hp="+dragon.getHealth()+" phase="+dragon.getPhaseManager().getCurrent().getType());
                if(dragon!=null) dragon.setAiDisabled(false);
            });
            case 1390 -> onServer(c,p -> {
                var w=p.getServerWorld(); var fight=w.getEnderDragonFight();
                var a=p.getServer().getAdvancementLoader().get(new Identifier("minecraft:end/kill_dragon"));
                boolean won=fight!=null && fight.hasPreviouslyKilled() && a!=null && p.getAdvancementTracker().getProgress(a).isDone();
                check("dragon_victory",won);
                if(!won) return;
                var center=fight.toData().exitPortalLocation().orElseThrow();
                for (var candidate:BlockPos.iterate(center.add(-4,-3,-4),center.add(4,3,4))) {
                    if(w.getBlockState(candidate).isOf(Blocks.END_PORTAL)) {
                        p.teleport(w,candidate.getX()+.5,candidate.getY()+2,candidate.getZ()+.5,0,0); break;
                    }
                }
            });
            case 1490 -> {
                boolean credits=sawCredits;
                onServer(c,p -> check("credits_return",credits && p.getWorld().getRegistryKey()==World.OVERWORLD));
            }
            case 1500 -> finish(c);
        }
    }

    private void finish(MinecraftClient c) {
        finished=true;
        c.world.disconnect();
        var title=new TitleScreen(); c.disconnect(title); c.setScreen(title);
    }

    private void filterTrial(MinecraftClient c,int t) {
        switch (t) {
            case 35 -> onServer(c,p -> {
                var w=p.getServerWorld();
                w.setBlockState(new BlockPos(0,Y-1,0),Blocks.STONE.getDefaultState());
                w.setBlockState(new BlockPos(0,Y-1,-12),Blocks.STONE.getDefaultState());
                w.setBlockState(WORK,Blocks.OAK_LOG.getDefaultState());
                station(p);
                var item=new ItemStack(Items.APPLE);
                item.setCustomName(Text.literal("fixture-private-item-sentinel")); p.getInventory().setStack(0,item);
            });
            case 60 -> { c.setScreen(null); c.player.setYaw(0); c.player.setPitch(0); }
            case 75 -> c.setScreen(new ChatScreen("fixture-private-chat-sentinel"));
            case 83 -> c.setScreen(null);
            case 88 -> onServer(c,p -> p.teleport(p.getServerWorld(),.5,Y,-11.5,0,0));
            case 110 -> onServer(c,p -> markPublished((IntegratedServer)p.getServer(),true));
            case 130 -> onServer(c,p -> give(p,4,Items.NETHER_STAR));
            case 150 -> onServer(c,p -> {
                check("published_inventory",p.getServer().isRemote() && p.getInventory().count(Items.NETHER_STAR)==1);
                p.getInventory().removeStack(4);
            });
            case 165 -> onServer(c,p -> markPublished((IntegratedServer)p.getServer(),false));
            case 200 -> finish(c);
        }
    }

    private static void markPublished(IntegratedServer server,boolean value) {
        // Exercise the actual isRemote() gate without advertising the test world or opening a listening socket.
        String field=net.fabricmc.loader.api.FabricLoader.getInstance().getMappingResolver()
                .mapFieldName("intermediary","net.minecraft.class_1132","field_5522","I");
        try {
            var port=IntegratedServer.class.getDeclaredField(field);
            port.setAccessible(true);
            port.setInt(server,value?0:-1);
            check(value?"published_flag":"private_again",server.isRemote()==value);
        } catch(ReflectiveOperationException error) { throw new IllegalStateException(error); }
    }
    private static void station(ServerPlayerEntity p) { p.teleport(p.getServer().getOverworld(),.5,Y,.5,0,0); }
    private static EnderDragonPart torso(EnderDragonEntity boss) {
        for (var part:boss.getBodyParts()) if ("body".equals(part.name)) return part;
        throw new IllegalStateException("Missing dragon body part");
    }
    private static void give(ServerPlayerEntity p,int slot,Item item) { p.getInventory().setStack(slot,new ItemStack(item)); }
    private static void select(MinecraftClient c,int slot) { c.player.getInventory().selectedSlot=slot; }
    private static void frame(ServerWorld w,int x,int z,Direction facing,boolean eye) {
        w.setBlockState(new BlockPos(x,Y-1,z),Blocks.END_PORTAL_FRAME.getDefaultState()
                .with(EndPortalFrameBlock.FACING,facing).with(EndPortalFrameBlock.EYE,eye));
    }
    private static void useBlock(MinecraftClient c,BlockPos pos,Direction side) {
        var point=Vec3d.ofCenter(pos).add(Vec3d.of(side.getVector()).multiply(.5));
        c.interactionManager.interactBlock(c.player,Hand.MAIN_HAND,new BlockHitResult(point,side,pos,false));
    }
    private static void click(MinecraftClient c,int slot,int button,SlotActionType type) {
        var h=c.player.currentScreenHandler;
        if(slot<h.slots.size()) c.interactionManager.clickSlot(h.syncId,slot,button,type,c.player);
    }
    private static void clickItem(MinecraftClient c,Item item,SlotActionType type) {
        for(var s:c.player.currentScreenHandler.slots) if(s.inventory==c.player.getInventory() && s.getStack().isOf(item)) {
            click(c,s.id,0,type); return;
        }
    }
    private static void onServer(MinecraftClient c,Consumer<ServerPlayerEntity> action) {
        var server=c.getServer(); var uuid=c.player.getUuid();
        server.execute(() -> action.accept(server.getPlayerManager().getPlayer(uuid)));
    }
    private static void check(String name,boolean passed) { System.out.println("FUNCTIONAL "+name+" "+passed); }
}
