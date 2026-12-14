package org.ainative.verification;

import java.nio.file.Files;
import java.nio.file.Path;
import java.util.UUID;
import net.fabricmc.api.ClientModInitializer;
import net.fabricmc.fabric.api.client.event.lifecycle.v1.ClientTickEvents;
import net.fabricmc.fabric.api.client.screen.v1.Screens;
import net.fabricmc.loader.api.FabricLoader;
import net.minecraft.client.MinecraftClient;
import net.minecraft.client.gui.screen.TitleScreen;
import net.minecraft.client.gui.widget.ButtonWidget;
import net.minecraft.client.option.KeyBinding;
import net.minecraft.client.util.InputUtil;
import net.minecraft.entity.EquipmentSlot;
import net.minecraft.item.ItemStack;
import net.minecraft.item.Items;
import net.minecraft.registry.RegistryKeys;
import net.minecraft.resource.DataConfiguration;
import net.minecraft.util.Identifier;
import net.minecraft.world.*;
import net.minecraft.world.gen.GeneratorOptions;
import net.minecraft.world.gen.WorldPresets;
import net.minecraft.world.level.LevelInfo;
import org.lwjgl.glfw.GLFW;

/** Test-only mod. The normal random-world release never installs this JAR. */
public final class GamerAcceptance implements ClientModInitializer {
    private String scenario,world;
    private Path stopFile;
    private boolean created,leaving,reopened,closingClient,enteredEnd;
    private int previousBossBucket=-1, previousCrystals=-1;
    private int tick,returnTicks,endTicks,lowHealthStartedAt;
    private volatile boolean deathIssued;
    private boolean checkedDeathReturn;
    @Override public void onInitializeClient() {
        scenario=System.getProperty("mc.gamer.verify","");
        var dir=FabricLoader.getInstance().getGameDir();
        if(!Files.isRegularFile(dir.resolve(".observation-test-instance"))) return;
        if(scenario.equals("natural-fresh") || scenario.equals("natural-resume")) {
            new NaturalGamerRun(dir, scenario.equals("natural-resume")).register();
            return;
        }
        if(!java.util.Set.of("controls","end","archery","resume-archery","resume-low-health","resume-end","ranged","eyes","stronghold","resume-stronghold","resume-stronghold-end","resume-anchor","resume-recover","nether").contains(scenario)) return;
        stopFile = dir.resolve(".mc-gamer-stop");
        ClientTickEvents.END_CLIENT_TICK.register(this::tick);
    }
    private void tick(MinecraftClient c) {
        if(closingClient) return;
        if(c.currentScreen instanceof TitleScreen title && c.getOverlay()==null && c.getServer()==null) {
            if (!leaving && Files.isRegularFile(stopFile)) {closingClient=true; c.scheduleStop(); return;}
            if(leaving) {
                check("released_on_disconnect",c.options.pauseOnLostFocus);
                if(scenario.equals("controls") && !reopened) {
                    var button=Screens.getButtons(title).stream().filter(b->b.getMessage().getString().equals("继续 AI 挑战")).findFirst().orElseThrow();
                    leaving=false; reopened=true; tick=0;
                    ((ButtonWidget)button).onPress(); return;
                }
                closingClient=true; c.scheduleStop(); return;
            }
            if(created) return;
            created=true; c.options.pauseOnLostFocus=true;
            if(scenario.equals("controls")) {
                var button=Screens.getButtons(title).stream().filter(b->b.getMessage().getString().equals("AI 生存挑战")).findFirst().orElseThrow();
                ((ButtonWidget)button).onPress();
            } else if(scenario.startsWith("resume-")) {
                world=System.getProperty("mc.gamer.verifySave","");
                String namePattern = switch (scenario) {
                    case "resume-low-health" -> "AI-Gamer-[0-9]{8}-[0-9]{6}-[0-9a-f]{8}";
                    case "resume-archery" -> "archery-[a-f0-9-]{36}";
                    case "resume-end" -> "end-combat-[a-f0-9-]{36}";
                    default -> "stronghold-[a-f0-9-]{36}";
                };
                if(!world.matches(namePattern) || !c.getLevelStorage().levelExists(world)) throw new AssertionError("Expected previous test save");
                c.createIntegratedServerLoader().start(title,world);
            } else {
                world=(scenario.equals("end")?"end-combat":scenario)+"-"+UUID.randomUUID();
                c.createIntegratedServerLoader().createAndStart(world,new LevelInfo(world,GameMode.SURVIVAL,false,Difficulty.NORMAL,
                        false,new GameRules(),DataConfiguration.SAFE_MODE),GeneratorOptions.createRandom(),
                        r->r.get(RegistryKeys.WORLD_PRESET).getOrThrow(WorldPresets.DEFAULT).createDimensionsRegistryHolder());
            }
            return;
        }
        if(!created || c.player==null || c.getServer()==null || c.world==null) return;
        ++tick;
        if (!leaving && tick % 20 == 0 && Files.isRegularFile(stopFile)) { leave(c); return; }
        if (scenario.equals("resume-low-health")) {
            verifyLowHealth(c);
            return;
        }
        if(scenario.equals("controls")) {
            if(reopened) {
                if(tick==80) {
                    check("same_save_resumed",world.equals(c.getServer().getSaveProperties().getLevelName()) &&
                            !c.options.pauseOnLostFocus && ownsInputs());
                    leave(c);
                }
                return;
            }
            if(tick==30) world=c.getServer().getSaveProperties().getLevelName();
            if(tick==120) {check("menu_started_challenge",!c.options.pauseOnLostFocus);toggle();}
            if(tick==145) {check("paused",c.options.pauseOnLostFocus);toggle();}
            if(tick==190) {check("resumed",!c.options.pauseOnLostFocus);leave(c);}
        } else if(scenario.equals("ranged") && world.equals(c.getServer().getSaveProperties().getLevelName())) {
            if(tick==40) {
                var server=c.getServer(); var id=c.player.getUuid();
                server.execute(()->{
                    var inv=server.getPlayerManager().getPlayer(id).getInventory();
                    var p=server.getPlayerManager().getPlayer(id);
                    p.equipStack(EquipmentSlot.HEAD,new ItemStack(Items.IRON_HELMET));
                    p.equipStack(EquipmentSlot.CHEST,new ItemStack(Items.IRON_CHESTPLATE));
                    p.equipStack(EquipmentSlot.LEGS,new ItemStack(Items.IRON_LEGGINGS));
                    p.equipStack(EquipmentSlot.FEET,new ItemStack(Items.IRON_BOOTS));
                    for(int i=0;i<36;i++) inv.setStack(i,new ItemStack(Items.COBBLESTONE,64));
                    inv.setStack(0,new ItemStack(Items.DIAMOND_PICKAXE)); inv.setStack(1,new ItemStack(Items.BOW));
                    inv.setStack(2,new ItemStack(Items.CRAFTING_TABLE)); inv.setStack(3,new ItemStack(Items.STICK,16));
                    inv.setStack(4,new ItemStack(Items.FLINT,16)); inv.setStack(5,new ItemStack(Items.FEATHER,16));
                    inv.setStack(6,new ItemStack(Items.COOKED_BEEF,16));
                });
            }
            if(tick==70) toggle();
            if(tick>75 && c.player.getInventory().count(Items.ARROW)>=48) returnTicks++;
            if(returnTicks==160 || tick==2400) {
                check("ranged_kit_under_pressure",c.player.getInventory().count(Items.BOW)>0 && c.player.getInventory().count(Items.ARROW)>=48);
                leave(c);
            }
        } else if(world.equals(c.getServer().getSaveProperties().getLevelName())) {
            if(scenario.equals("resume-anchor") && tick==50) {
                var server=c.getServer();var id=c.player.getUuid();
                server.execute(()->{
                    var p=server.getPlayerManager().getPlayer(id);
                    // Previously observed natural room from the closed stronghold fixture; no room or bed is edited.
                    p.teleport(server.getOverworld(),-1096.7,-4.2,-1269.1,0,0);
                    check("fixture_original_ring",server.getOverworld().getBlockState(new net.minecraft.util.math.BlockPos(-1097,-5,-1267))
                            .isOf(net.minecraft.block.Blocks.END_PORTAL_FRAME));
                });
            }
            if(c.world.getRegistryKey()==World.END) endTicks++;
            if(scenario.equals("resume-anchor") && !deathIssued && endTicks>=100 && endTicks%20==0 && c.world.getRegistryKey()==World.END) {
                var server=c.getServer();var id=c.player.getUuid();
                server.execute(()->{
                    var p=server.getPlayerManager().getPlayer(id);
                    if(p.isInTeleportationState() || !p.isAlive()) return;
                    var spawn=p.getSpawnPointPosition();
                    check("native_bed_near_room",spawn!=null && spawn.isWithinDistance(new net.minecraft.util.math.Vec3d(-1097,-5,-1267),14));
                    p.kill();
                    deathIssued=!p.isAlive();
                });
            }
            if(scenario.equals("resume-anchor") && deathIssued && !checkedDeathReturn && c.world.getRegistryKey()==World.OVERWORLD && c.player.isAlive()) {
                check("death_returned_to_room",c.player.getPos().distanceTo(new net.minecraft.util.math.Vec3d(-1097,-5,-1267))<16);
                checkedDeathReturn=true;
            }
            if(c.world.getRegistryKey()==World.END) enteredEnd=true;
            if(tick%100==0 && c.world.getRegistryKey()==World.END) {
                var server=c.getServer();
                server.execute(()->{
                    var w=server.getWorld(World.END);
                    var fight=w.getEnderDragonFight();
                    if(fight!=null && fight.getAliveEndCrystals()!=previousCrystals) {
                        previousCrystals=fight.getAliveEndCrystals();
                        System.out.println("GAMER_VERIFY native_crystals "+previousCrystals);
                    }
                    if(fight==null || fight.getDragonUuid()==null ||
                            !(w.getEntity(fight.getDragonUuid()) instanceof net.minecraft.entity.boss.dragon.EnderDragonEntity boss)) return;
                    int bucket=(int)Math.ceil(boss.getHealth()/10);
                    if(bucket!=previousBossBucket) {
                        previousBossBucket=bucket;
                        System.out.println("GAMER_VERIFY native_dragon_hp "+boss.getHealth()+"/"+boss.getMaxHealth());
                    }
                });
            }
            if(tick==60 && !scenario.startsWith("resume-")) {
                var server=c.getServer(); var id=c.player.getUuid();
                server.execute(()->{
                    var p=server.getPlayerManager().getPlayer(id);
                    p.equipStack(EquipmentSlot.HEAD,new ItemStack(Items.DIAMOND_HELMET));
                    p.equipStack(EquipmentSlot.CHEST,new ItemStack(Items.DIAMOND_CHESTPLATE));
                    p.equipStack(EquipmentSlot.LEGS,new ItemStack(Items.DIAMOND_LEGGINGS));
                    p.equipStack(EquipmentSlot.FEET,new ItemStack(Items.DIAMOND_BOOTS));
                    p.equipStack(EquipmentSlot.OFFHAND,new ItemStack(Items.SHIELD));
                    var inv=p.getInventory();
                    inv.setStack(0,new ItemStack(Items.DIAMOND_SWORD)); inv.setStack(1,new ItemStack(Items.DIAMOND_PICKAXE));
                    inv.setStack(2,new ItemStack(Items.BOW)); inv.setStack(3,new ItemStack(Items.WATER_BUCKET));
                    inv.setStack(4,new ItemStack(Items.COOKED_BEEF,48)); inv.setStack(5,new ItemStack(Items.COBBLESTONE,64));
                    inv.setStack(9,new ItemStack(Items.ARROW,64)); inv.setStack(10,new ItemStack(Items.COBBLESTONE,64));
                    for(int i=12;i<22;i++) inv.setStack(i,new ItemStack(Items.WHITE_BED));
                    if(scenario.equals("archery")) {
                        for(int i=12;i<22;i++) inv.setStack(i,ItemStack.EMPTY);
                        inv.setStack(12,new ItemStack(Items.SPECTRAL_ARROW,64));
                        inv.setStack(13,new ItemStack(Items.CARVED_PUMPKIN));
                    }
                    if(scenario.equals("stronghold") || scenario.equals("eyes")) {
                        if(scenario.equals("eyes")) {
                            inv.setStack(22,new ItemStack(Items.ENDER_PEARL,13));
                            inv.setStack(27,new ItemStack(Items.BLAZE_ROD,7));
                        } else inv.setStack(22,new ItemStack(Items.ENDER_EYE,16));
                        inv.setStack(23,new ItemStack(Items.OBSIDIAN));
                        inv.setStack(24,new ItemStack(Items.CRAFTING_TABLE));inv.setStack(25,new ItemStack(Items.OAK_LOG,8));
                        inv.setStack(26,new ItemStack(Items.RED_BED));
                    } else if(scenario.equals("nether")) {
                        p.equipStack(EquipmentSlot.HEAD,new ItemStack(Items.GOLDEN_HELMET));
                        inv.setStack(22,new ItemStack(Items.GOLD_INGOT,64));inv.setStack(23,new ItemStack(Items.FLINT_AND_STEEL));
                        inv.setStack(24,new ItemStack(Items.CRAFTING_TABLE));inv.setStack(25,new ItemStack(Items.OAK_LOG,12));
                        p.moveToWorld(server.getWorld(World.NETHER));
                    } else p.moveToWorld(server.getWorld(World.END));
                });
            }
            int startTick=scenario.startsWith("resume-") && !scenario.equals("resume-anchor")?30:150;
            if(tick==startTick) {
                var expected=scenario.endsWith("stronghold") || scenario.equals("eyes") || scenario.equals("resume-anchor") || scenario.equals("resume-recover")?
                        World.OVERWORLD:scenario.equals("nether")?World.NETHER:World.END;
                check("stocked_"+scenario+"_entry",c.world.getRegistryKey()==expected);toggle();
            }
            if(scenario.equals("eyes") && tick>startTick) {
                var inv=c.player.getInventory();
                if(inv.count(Items.ENDER_EYE)==13 && inv.count(Items.ENDER_PEARL)==0) {
                    check("crafted_eyes_from_rods_and_pearls",true);
                    toggle();
                    leave(c); return;
                }
                if(tick==startTick+2400) check("crafted_eyes_from_rods_and_pearls",false);
            }
            if(scenario.equals("archery") && tick==startTick+1200)
                check("pumpkin_equipped_in_end",c.player.getEquippedStack(EquipmentSlot.HEAD).isOf(Items.CARVED_PUMPKIN));
            boolean returned=enteredEnd && tick>200 && c.world.getRegistryKey()==World.OVERWORLD && c.options.pauseOnLostFocus;
            returnTicks=returned?returnTicks+1:0;
            if(returnTicks>=60 && !leaving) {
                leaving=true;
                var server=c.getServer(); var id=c.player.getUuid();
                server.execute(()->{
                    var p=server.getPlayerManager().getPlayer(id);
                    var a=server.getAdvancementLoader().get(new Identifier("end/kill_dragon"));
                    boolean credited=a!=null && p.getAdvancementTracker().getProgress(a).isDone();
                    System.out.println("GAMER_VERIFY player_credited_after_return "+credited);
                    c.execute(()->leave(c));
                });
            }
        }
    }
    private void verifyLowHealth(MinecraftClient client) {
        if (tick == 30) {
            check("low_health_starts_on_end_island", client.world.getRegistryKey() == World.END
                    && client.player.isOnGround());
            var server = client.getServer();
            var id = client.player.getUuid();
            server.execute(() -> {
                var player = server.getPlayerManager().getPlayer(id);
                player.equipStack(EquipmentSlot.OFFHAND, ItemStack.EMPTY);
                player.setHealth(8);
                player.getHungerManager().setFoodLevel(17);
                player.getHungerManager().setSaturationLevel(0);
            });
        }
        if (lowHealthStartedAt == 0) {
            if (tick > 30 && client.player.getHealth() == 8 && client.player.getHungerManager().getFoodLevel() == 17) {
                lowHealthStartedAt = tick;
                check("low_health_fixture_ready", true);
                toggle();
            } else if (tick >= 120) {
                check("low_health_fixture_ready", false);
            }
            return;
        }
        if (leaving) return;
        int elapsed = tick - lowHealthStartedAt;
        if (elapsed <= 240 && elapsed % 20 == 0) {
            System.out.printf("GAMER_VERIFY low_health_input health=%.2f hunger=%d held=%b using=%b use_ticks=%d%n",
                    client.player.getHealth(), client.player.getHungerManager().getFoodLevel(), client.options.useKey.isPressed(),
                    client.player.isUsingItem(), client.player.getItemUseTime());
        }
        boolean stillInEnd = client.world.getRegistryKey() == World.END && client.player.isAlive();
        boolean recovered = stillInEnd && client.player.getHealth() > 12;
        if (recovered || !stillInEnd || elapsed >= 1800) {
            System.out.println("GAMER_VERIFY end_combat_regenerated_from_low_health " + recovered);
            leave(client);
        }
    }
    private static boolean ownsInputs() {
        try {return (boolean)Class.forName("org.ainative.gamer.SurvivalChallenge").getMethod("ownsInputs").invoke(null);}
        catch(ReflectiveOperationException e) {throw new AssertionError(e);}
    }
    private static void toggle() { KeyBinding.onKeyPressed(InputUtil.fromKeyCode(GLFW.GLFW_KEY_F8,0)); }
    private void leave(MinecraftClient c) {
        leaving=true; c.world.disconnect(); var title=new TitleScreen(); c.disconnect(title); c.setScreen(title);
    }
    private static void check(String label,boolean value) {
        System.out.println("GAMER_VERIFY "+label+" "+value);
        if(!value) throw new AssertionError(label);
    }
}
