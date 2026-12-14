package org.ainative.gamer;

import org.ainative.strategy.modules.GameBehaviors.ActivityBudget;
import org.ainative.strategy.modules.GameBehaviors.RecipePreparation;

import adris.altoclef.AltoClef;
import adris.altoclef.TaskCatalogue;
import adris.altoclef.tasks.resources.TradeWithPiglinsTask;
import adris.altoclef.tasks.resources.GetBuildingMaterialsTask;
import adris.altoclef.tasks.resources.CollectBlazeRodsTask;
import adris.altoclef.tasks.resources.SatisfyMiningRequirementTask;
import adris.altoclef.tasks.construction.compound.ConstructNetherPortalObsidianTask;
import adris.altoclef.tasks.construction.compound.ConstructNetherPortalBucketTask;
import adris.altoclef.tasks.resources.CollectFoodTask;
import adris.altoclef.tasks.movement.GetToXZTask;
import adris.altoclef.tasks.movement.DefaultGoToDimensionTask;
import adris.altoclef.util.Dimension;
import adris.altoclef.util.MiningRequirement;
import adris.altoclef.tasks.speedrun.beatgame.BeatMinecraftTask;
import adris.altoclef.tasksystem.Task;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.time.LocalDateTime;
import java.time.format.DateTimeFormatter;
import java.util.HashMap;
import java.util.Map;
import java.util.UUID;
import net.fabricmc.api.ClientModInitializer;
import net.fabricmc.loader.api.FabricLoader;
import net.fabricmc.fabric.api.client.event.lifecycle.v1.ClientTickEvents;
import net.fabricmc.fabric.api.client.keybinding.v1.KeyBindingHelper;
import net.fabricmc.fabric.api.client.screen.v1.ScreenEvents;
import net.fabricmc.fabric.api.client.screen.v1.Screens;
import net.fabricmc.fabric.api.event.lifecycle.v1.ServerTickEvents;
import net.fabricmc.fabric.api.entity.event.v1.ServerPlayerEvents;
import net.fabricmc.fabric.api.entity.event.v1.ServerLivingEntityEvents;
import net.fabricmc.fabric.api.event.player.AttackBlockCallback;
import net.minecraft.client.MinecraftClient;
import net.minecraft.client.gui.screen.CreditsScreen;
import net.minecraft.client.gui.screen.DeathScreen;
import net.minecraft.client.gui.screen.GameMenuScreen;
import net.minecraft.client.gui.screen.TitleScreen;
import net.minecraft.client.gui.tooltip.Tooltip;
import net.minecraft.client.gui.widget.ButtonWidget;
import net.minecraft.entity.player.PlayerInventory;
import net.minecraft.client.option.KeyBinding;
import net.minecraft.client.util.InputUtil;
import net.minecraft.item.Items;
import net.minecraft.item.BedItem;
import net.minecraft.registry.RegistryKeys;
import net.minecraft.resource.DataConfiguration;
import net.minecraft.server.integrated.IntegratedServer;
import net.minecraft.text.Text;
import net.minecraft.util.Identifier;
import net.minecraft.util.math.BlockPos;
import net.minecraft.block.Blocks;
import net.minecraft.world.Difficulty;
import net.minecraft.world.GameMode;
import net.minecraft.world.GameRules;
import net.minecraft.world.World;
import net.minecraft.world.gen.GeneratorOptions;
import net.minecraft.world.gen.WorldPresets;
import net.minecraft.world.level.LevelInfo;
import org.lwjgl.glfw.GLFW;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

public final class SurvivalChallenge implements ClientModInitializer {
    private static final Logger LOG = LoggerFactory.getLogger("mc_ai_gamer");
    private static final Identifier KILL = new Identifier("end/kill_dragon");
    private static final DateTimeFormatter DATE = DateTimeFormatter.ofPattern("yyyyMMdd-HHmmss");
    private enum Mode { IDLE, RUNNING, PAUSED, COMPLETE }
    private enum Goal { LOGS, WOODEN_PICKAXE, TOOLS, FOOD, BOW, ARROWS, GOLD, ENTER_NETHER, PORTAL_BUILD, BARTER, FORTRESS, RESTOCK, EYES, PUMPKIN, POTION, PICKUP, RELOCATE, END_SUPPLIES, RECOVERY_BLOCKS, STRONGHOLD, END_COVER, END_APPROACH, END_BATTLE, EXPEDITION }
    private static SurvivalChallenge instance;
    public static boolean ownsInputs() {return instance!=null && instance.mode==Mode.RUNNING;}
    public static boolean handlesEndCombat() {
        if (!ownsInputs() || instance.goal != Goal.END_BATTLE || instance.task == null) return false;
        var client = MinecraftClient.getInstance();
        return client.world != null && client.world.getRegistryKey() == World.END;
    }
    public static boolean needsRecoveryDefense() {
        if (!ownsInputs()) return false;
        var client = MinecraftClient.getInstance();
        if (client.world == null || client.world.getRegistryKey() != World.OVERWORLD || client.player == null) return false;
        return instance.goal == Goal.STRONGHOLD && client.player.getHealth() < 16
                || instance.goal == Goal.RECOVERY_BLOCKS && instance.rebuildEndKit && client.player.getArmor() < 8;
    }
    static BlockPos cachePosition() {return instance.portalChest;}
    static void rememberCache(BlockPos chest) {instance.portalChest=chest;}
    public static void releaseWorld(MinecraftClient client) {
        if(instance!=null && instance.owner!=null) instance.reset(client);
    }
    public static boolean idleFlightCannotHeal() {
        if(!ownsInputs()) return false;
        var c=MinecraftClient.getInstance();
        if(c.player==null || c.world==null || c.player.getHealth()>10 || c.player.hurtTime>0 ||
                c.player.isOnFire() || c.player.getInventory().main.stream().anyMatch(net.minecraft.item.ItemStack::isFood)) return false;
        var box=c.player.getBoundingBox().expand(9);
        if(c.world.getRegistryKey()!=World.END && !c.world.getEntitiesByClass(net.minecraft.entity.mob.HostileEntity.class,
                c.player.getBoundingBox().expand(16,6,16),e->e.isAlive() && (c.player.canSee(e) || c.player.squaredDistanceTo(e)<16)).isEmpty()) return false;
        return c.world.getEntitiesByClass(net.minecraft.entity.mob.EndermanEntity.class,box,e->e.isAlive() && e.isAngry()).isEmpty()
                && c.world.getEntitiesByClass(net.minecraft.entity.projectile.DragonFireballEntity.class,box,e->e.isAlive()).isEmpty()
                && c.world.getEntitiesByClass(net.minecraft.entity.AreaEffectCloudEntity.class,c.player.getBoundingBox().expand(2),e->e.isAlive()).isEmpty();
    }
    private record Owner(IntegratedServer server, UUID player) {}
    private record Proof(Owner owner, boolean victory, boolean overworld,BlockPos respawn) {}
    private volatile Owner owner;
    private volatile Proof proof;
    private volatile long deaths;
    private long handledDeaths;
    private KeyBinding toggle;
    private final NetherSafety netherSafety=new NetherSafety();
    private final ProgressWatch progressWatch=new ProgressWatch();
    private final Map<Integer, Long> potionRetryAfter = new HashMap<>();
    private Mode mode = Mode.IDLE;
    private Task task;
    private Goal goal;
    private volatile BlockPos knownPortal;
    private volatile BlockPos portalChest;
    private boolean cacheChecked,skippedPumpkin;
    private Owner memoryOwner;
    private RecoveryMemory recoveryMemory;
    private volatile BlockPos lastEndDeath;
    private volatile boolean rebuildEndKit;
    private volatile java.lang.ref.WeakReference<net.minecraft.server.network.ServerPlayerEntity> armedLife=new java.lang.ref.WeakReference<>(null);
    private String pendingWorld;
    private boolean autoStarted, pendingFresh, bootstrap, provision, finishedTask, firstProof, previousFocusPause;
    private boolean endKitChecked;
    private volatile boolean sawCredits;
    private volatile Owner returned;
    private long ticks, finishedAt, startedGoal, lastGold,nextPotionPickup;
    private int portalCastTicks;
    private String lastActivity = "";

    @Override public void onInitializeClient() {
        instance=this;
        AttackBlockCallback.EVENT.register((player,world,hand,pos,face)->
                world.isClient() && ownsInputs() && netherSafety.protectedBed(pos)?
                        net.minecraft.util.ActionResult.FAIL:net.minecraft.util.ActionResult.PASS);
        toggle = KeyBindingHelper.registerKeyBinding(new KeyBinding("key.mc_ai_gamer.toggle", InputUtil.Type.KEYSYM,
                GLFW.GLFW_KEY_F8, "MC AI Gamer"));
        ScreenEvents.AFTER_INIT.register((client, screen, width, height) -> {
            if (screen instanceof TitleScreen) {
                var button = ButtonWidget.builder(Text.literal("AI 生存挑战"), b -> newWorld(client))
                        .dimensions(width - 105, 6, 100, 20).tooltip(Tooltip.of(Text.literal("创建新的随机生存世界并交给 AI"))).build();
                Screens.getButtons(screen).add(button);
                String previous=previousWorld(client);
                if(previous!=null) Screens.getButtons(screen).add(ButtonWidget.builder(Text.literal("继续 AI 挑战"), b -> resumeWorld(client,previous))
                        .dimensions(width-105,28,100,20).build());
            } else if (screen instanceof GameMenuScreen && client.getServer()!=null && !client.getServer().isRemote()) {
                var button = ButtonWidget.builder(Text.literal(mode==Mode.RUNNING?"暂停 AI":"开始 / 继续 AI"), b -> {
                    client.setScreen(null);
                    toggle(client);
                }).dimensions(width-110,6,104,20).build();
                Screens.getButtons(screen).add(button);
            }
            if (screen instanceof CreditsScreen && mode==Mode.RUNNING && client.world!=null &&
                    client.world.getRegistryKey()==World.END) sawCredits=true;
        });
        net.fabricmc.fabric.api.client.event.lifecycle.v1.ClientLifecycleEvents.CLIENT_STOPPING.register(SurvivalChallenge::releaseWorld);
        ServerLivingEntityEvents.AFTER_DEATH.register((entity,damage)->{
            Owner actor=owner;
            if(entity instanceof net.minecraft.server.network.ServerPlayerEntity fallen && actor!=null &&
                    actor.server()==fallen.getServer() && actor.player().equals(fallen.getUuid()) &&
                    fallen.getWorld().getRegistryKey()==World.END && lastEndDeath!=null && armedLife.get()!=fallen)
                rebuildEndKit=true;
            if(entity instanceof net.minecraft.server.network.ServerPlayerEntity p && actor!=null && actor.server()==p.getServer() &&
                    actor.player().equals(p.getUuid()) && p.getWorld().getRegistryKey()==World.END &&
                    (lastEndDeath==null || armedLife.get()==p)) {
                lastEndDeath=p.getBlockPos().toImmutable();
                LOG.info("Remembered actual End death location {}",lastEndDeath.toShortString());
            }
        });
        ServerPlayerEvents.AFTER_RESPAWN.register((oldPlayer,newPlayer,alive) -> {
            Owner actor=owner;
            if(actor!=null && !alive && actor.server()==newPlayer.getServer() && actor.player().equals(newPlayer.getUuid())) {
                // The old entity can already carry its respawn coordinates. The death event owns the drop location.
                if(lastEndDeath==null) newPlayer.getLastDeathPos().filter(pos->pos.getDimension()==World.END)
                        .ifPresent(pos->lastEndDeath=pos.getPos().toImmutable());
                deaths++;
            }
            if(actor!=null && alive && sawCredits && actor.server()==newPlayer.getServer() &&
                    actor.player().equals(newPlayer.getUuid()) && oldPlayer.getWorld().getRegistryKey()==World.END &&
                    newPlayer.getWorld().getRegistryKey()==World.OVERWORLD) returned=actor;
        });
        net.fabricmc.fabric.api.event.lifecycle.v1.ServerLifecycleEvents.SERVER_STOPPED.register(server -> {
            if(memoryOwner!=null && memoryOwner.server()==server) {memoryOwner=null;recoveryMemory=null;}
        });
        ServerTickEvents.END_SERVER_TICK.register(server -> {
            Owner actor=owner;
            if(actor==null || actor.server()!=server || actor.server().isRemote()) return;
            var player=server.getPlayerManager().getPlayer(actor.player());
            if(player==null) return;
            if(memoryOwner!=actor) {
                memoryOwner=actor;
                recoveryMemory=server.getOverworld().getPersistentStateManager().getOrCreate(
                        RecoveryMemory::read,RecoveryMemory::new,"mc_ai_gamer_recovery_"+actor.player());
                if(recoveryMemory.portal!=null) knownPortal=recoveryMemory.portal;
                portalChest=recoveryMemory.chest;
                if(recoveryMemory.death!=null) {
                    lastEndDeath=recoveryMemory.death;rebuildEndKit=recoveryMemory.refit;
                } else if(lastEndDeath!=null && player.getWorld().getRegistryKey()==World.OVERWORLD && player.getArmor()<8) {
                    // Older saves may have no record of what was dropped in the End.
                    rebuildEndKit=true;
                }
            }
            recoveryMemory.update(lastEndDeath,knownPortal,portalChest,rebuildEndKit);
            if(player.getWorld().getRegistryKey()==World.END && player.isAlive() && player.getArmor()>=8 && armedLife.get()!=player)
                armedLife=new java.lang.ref.WeakReference<>(player);
            var advancement=server.getAdvancementLoader().get(KILL);
            var end=server.getWorld(World.END);
            boolean won=advancement!=null && player.getAdvancementTracker().getProgress(advancement).isDone()
                    && end!=null && end.getEnderDragonFight()!=null && end.getEnderDragonFight().hasPreviouslyKilled();
            proof=new Proof(actor,won,player.getWorld().getRegistryKey()==World.OVERWORLD,
                    player.getSpawnPointDimension()==World.OVERWORLD?player.getSpawnPointPosition():null);
        });
        ClientTickEvents.END_CLIENT_TICK.register(this::tick);
    }

    private void newWorld(MinecraftClient c) {
        if(!(c.currentScreen instanceof TitleScreen) || c.getServer()!=null) return;
        pendingFresh=true;
        pendingWorld="AI-Gamer-"+DATE.format(LocalDateTime.now())+"-"+UUID.randomUUID().toString().substring(0,8);
        LOG.info("Creating challenge world {}",pendingWorld);
        c.createIntegratedServerLoader().createAndStart(pendingWorld,
                new LevelInfo(pendingWorld,GameMode.SURVIVAL,false,Difficulty.NORMAL,false,new GameRules(),DataConfiguration.SAFE_MODE),
                GeneratorOptions.createRandom(),r -> r.get(RegistryKeys.WORLD_PRESET).getOrThrow(WorldPresets.DEFAULT).createDimensionsRegistryHolder());
    }

    private static Path lastWorldFile() {
        return FabricLoader.getInstance().getGameDir().resolve("mc-ai-gamer/last-world.txt");
    }
    private static String previousWorld(MinecraftClient c) {
        Path file=lastWorldFile();
        try {
            if(!Files.isRegularFile(file) || Files.size(file)>120) return null;
            String name=Files.readString(file).trim();
            return name.matches("AI-Gamer-[0-9]{8}-[0-9]{6}-[0-9a-f]{8}") && c.getLevelStorage().levelExists(name)?name:null;
        } catch(IOException e) {LOG.warn("Cannot read last challenge",e);return null;}
    }
    private void resumeWorld(MinecraftClient client,String name) {
        if(!(client.currentScreen instanceof TitleScreen title) || client.getServer()!=null) return;
        pendingWorld=name; pendingFresh=false;
        client.createIntegratedServerLoader().start(title,name);
    }
    private static void rememberWorld(String name) {
        Path file=lastWorldFile();
        try {
            Files.createDirectories(file.getParent());
            Path temp=Files.createTempFile(file.getParent(),"last-world-",".tmp");
            try {
                Files.writeString(temp,name);
                Files.move(temp,file,StandardCopyOption.REPLACE_EXISTING,StandardCopyOption.ATOMIC_MOVE);
            } finally { Files.deleteIfExists(temp); }
        } catch(IOException e) {LOG.warn("Cannot update last challenge; it can still be opened from Singleplayer",e);}
    }

    private boolean eligible(MinecraftClient c) {
        return c.player!=null && c.world!=null && c.getServer()!=null && c.isInSingleplayer() && !c.getServer().isRemote()
                && c.interactionManager!=null && c.interactionManager.getCurrentGameMode()==GameMode.SURVIVAL
                && c.world.getDifficulty()!=Difficulty.PEACEFUL;
    }

    private void toggle(MinecraftClient c) {
        if(mode==Mode.RUNNING) { stop(c,Mode.PAUSED,"已暂停；F8 继续"); return; }
        if(mode==Mode.COMPLETE) { message(c,"本次挑战已完成"); return; }
        if(!eligible(c)) { message(c,"请进入非和平难度的单人生存世界"); return; }
        if(Boolean.getBoolean("native.observation.control")) { message(c,"请关闭外部动作控制参数，再启动 AI Gamer"); return; }
        var engine=AltoClef.getInstance();
        if(engine==null || engine.getUserTaskChain()==null || engine.getUserTaskChain().getCurrentTask()!=null) {
            message(c,"任务引擎尚未就绪或已有任务"); return;
        }
        if(mode==Mode.IDLE) {
            owner=new Owner(c.getServer(),c.player.getUuid());
            handledDeaths=deaths;
            if (c.world.getRegistryKey() == World.OVERWORLD && needsStoneTool(c.player.getInventory())) {
                bootstrap = true;
                provision = true;
            }
            if(c.player.getArmor()<8) lastEndDeath=c.player.getLastDeathPos().filter(pos->pos.getDimension()==World.END)
                    .map(pos->pos.getPos().toImmutable()).orElse(null);
            sawCredits=false; returned=null; firstProof=true;
        }
        previousFocusPause=c.options.pauseOnLostFocus;
        netherSafety.open(engine);
        c.options.pauseOnLostFocus=false;
        if(c.currentScreen instanceof GameMenuScreen) c.setScreen(null);
        mode=Mode.RUNNING;
        lastActivity="";
        finishedTask=false;
        message(c,"AI 已接管角色；F8 暂停");
    }

    private void tick(MinecraftClient c) {
        ticks++;
        if(!autoStarted && c.currentScreen instanceof TitleScreen && c.getOverlay()==null) {
            autoStarted=true;
            if(Boolean.getBoolean("mc.gamer.newWorld")) {newWorld(c);return;}
            if(Boolean.getBoolean("mc.gamer.resume")) {
                String previous=previousWorld(c);
                if(previous!=null) {resumeWorld(c,previous);return;}
            }
        }
        if (pendingWorld != null && eligible(c) && c.getOverlay() == null
                && pendingWorld.equals(c.getServer().getSaveProperties().getLevelName())) {
            if (c.currentScreen instanceof DeathScreen && !c.player.isAlive()) {
                c.player.requestRespawn();
                return;
            }
            if (c.currentScreen == null || c.currentScreen instanceof GameMenuScreen) {
                String name = pendingWorld;
                pendingWorld = null;
                bootstrap = pendingFresh;
                provision = pendingFresh;
                toggle(c);
                if (mode == Mode.RUNNING) rememberWorld(name);
            }
        }
        while(toggle.wasPressed()) toggle(c);
        if(mode!=Mode.RUNNING) return;
        if(c.getServer()==null || c.getServer()!=owner.server() || c.getServer().isRemote()) {reset(c);return;}
        if(c.player==null || c.world==null || c.interactionManager==null) return;
        if(!eligible(c)) {stop(c,Mode.PAUSED,"单人生存条件已改变");return;}
        if(c.currentScreen instanceof CreditsScreen credits) {sawCredits=true;credits.close();return;}
        var p=proof;
        if(p==null || p.owner()!=owner) return;
        if(p.victory() && p.overworld() && c.world.getRegistryKey()==World.OVERWORLD && (returned==owner || firstProof)) {
            stop(c,Mode.COMPLETE,returned==owner?"击龙成功，已返回主世界":"当前存档已有击龙记录"); return;
        }
        firstProof=false;
        if(c.currentScreen instanceof DeathScreen) {c.player.requestRespawn();return;}
        if(c.currentScreen instanceof GameMenuScreen || c.isPaused()) return;
        try {
            var engine=AltoClef.getInstance();
            if(deaths!=handledDeaths) {
                handledDeaths=deaths;
                cacheChecked=false;
                if(task!=null) releaseTask(engine);
                bootstrap=needsStoneTool(c.player.getInventory());
                provision=bootstrap;
                endKitChecked=false;
                LOG.info("Respawn observed; recomputing tasks from the new player's inventory");
            }
            netherSafety.update(c,engine,p.respawn());
            boolean inEnd=c.world.getRegistryKey()==World.END;
            boolean relocationExpired = !inEnd && goal == Goal.RELOCATE && task != null && ticks - startedGoal > 1200;
            boolean workStalled = !inEnd && task != null && goal != Goal.RELOCATE && goal != Goal.STRONGHOLD
                    && goal != Goal.POTION && progressWatch.stalled(c, ticks);
            var budget = ActivityBudget.choose(false, false, relocationExpired, workStalled);
            if (budget == ActivityBudget.TIMED_OUT) releaseTask(engine);
            if (budget == ActivityBudget.STALLED) {
                LOG.info("No inventory or exploration progress for 3600 ticks; leaving the local work area");
                if(goal==Goal.PUMPKIN) skippedPumpkin=true;
                releaseTask(engine);
                if(c.currentScreen instanceof net.minecraft.client.gui.screen.ingame.HandledScreen<?>) c.player.closeHandledScreen();
                // An explicit destination is valid even before the upstream runner calls onStart.
                double bearing=Math.toRadians(c.player.getYaw()+100+(ticks%91));
                submit(engine,Goal.RELOCATE,new GetToXZTask(c.player.getBlockX()-(int)Math.round(32*Math.sin(bearing)),
                        c.player.getBlockZ()+(int)Math.round(32*Math.cos(bearing))));
            }
            if(inEnd && task!=null && goal!=Goal.END_BATTLE && goal!=Goal.END_COVER && goal!=Goal.END_APPROACH) releaseTask(engine);
            if(!inEnd && (goal==Goal.END_BATTLE || goal==Goal.END_COVER || goal==Goal.END_APPROACH) && task!=null) releaseTask(engine);
            if(!inEnd) endKitChecked=false;
            if(inEnd && goal!=Goal.END_BATTLE && !endKitChecked && !p.victory()) {
                var inventory=c.player.getInventory();
                boolean needsCover=(inventory.count(Items.OBSIDIAN)>0 || inventory.count(Items.DIAMOND_PICKAXE)>0) &&
                        inventory.main.stream().anyMatch(stack -> stack.getItem() instanceof BedItem);
                // Mine pillar obsidian on the main island. A drop under the spawn platform can fall into the void.
                boolean needsApproach=!c.world.isChunkLoaded(0,0) ||
                        (needsCover && Math.hypot(c.player.getX(),c.player.getZ())>56);
                if(needsCover || needsApproach) {
                    if(task!=null && goal==Goal.EXPEDITION) releaseTask(engine);
                    if(task==null) {
                        submit(engine,needsApproach?Goal.END_APPROACH:Goal.END_COVER,
                                needsApproach?new GetToXZTask(0,0):new FountainCover());
                    }
                } else endKitChecked=true;
            }
            if(inEnd && (endKitChecked || p.victory()) && (goal!=Goal.END_BATTLE || task==null)) {
                if(task!=null) releaseTask(engine);
                submit(engine,Goal.END_BATTLE,new EndBattle(c.player.getArmor()<12?lastEndDeath:null,p.respawn()!=null));
            }
            if(c.world.getRegistryKey()!=World.NETHER && (goal==Goal.BARTER || goal==Goal.POTION || goal==Goal.RESTOCK || goal==Goal.FORTRESS) && task!=null) releaseTask(engine);
            if(c.world.getRegistryKey()==World.NETHER && (goal==Goal.ENTER_NETHER || goal==Goal.PORTAL_BUILD) && task!=null) releaseTask(engine);
            var pack=c.player.getInventory();
            boolean tryingNether = c.world.getRegistryKey() == World.OVERWORLD && task != null
                    && (goal == Goal.ENTER_NETHER || goal == Goal.EXPEDITION);
            if (!tryingNether) {
                portalCastTicks = 0;
            } else if (ticks % 20 == 0 && engine.getTaskRunner().getCurrentTaskChain() == engine.getUserTaskChain()) {
                boolean casting = engine.getUserTaskChain().getTasks().stream().anyMatch(ConstructNetherPortalBucketTask.class::isInstance);
                portalCastTicks = casting ? portalCastTicks + 20 : 0;
            }
            if (tryingNether && (portalCastTicks >= 2400 || goal == Goal.ENTER_NETHER && ticks - startedGoal >= 2400)) {
                releaseTask(engine);
                portalCastTicks = 0;
                submit(engine, Goal.PORTAL_BUILD, new ConstructNetherPortalObsidianTask());
            }
            if (c.world.getRegistryKey() == World.OVERWORLD && goal == Goal.PORTAL_BUILD && task != null
                    && ticks % 20 == 0 && activeNetherPortalNearby(c)) {
                releaseTask(engine);
                submit(engine, Goal.ENTER_NETHER, new DefaultGoToDimensionTask(Dimension.NETHER));
            }
            if(goal==Goal.PUMPKIN && task!=null && ticks-startedGoal>=3600 && pack.count(Items.PUMPKIN)==0) {
                skippedPumpkin=true;releaseTask(engine);
            }
            if(goal==Goal.END_SUPPLIES && task!=null && c.world.getRegistryKey()==World.OVERWORLD &&
                    pack.count(Items.IRON_PICKAXE)+pack.count(Items.DIAMOND_PICKAXE)==0 && pack.count(Items.DIAMOND)>=3) {
                releaseTask(engine);
                submit(engine,Goal.TOOLS,RangedSupplies.collect("diamond_pickaxe",1));
            }
            int eyes=pack.count(Items.ENDER_EYE);
            int pearlUnits=pack.count(Items.ENDER_PEARL)+eyes;
            int powder=pack.count(Items.BLAZE_POWDER);
            int powderUnits=powder+2*pack.count(Items.BLAZE_ROD)+eyes;
            int minimum=BeatMinecraftTask.getConfig().minimumEyes,target=BeatMinecraftTask.getConfig().targetEyes;
            var eyeRecipe = RecipePreparation.choose(eyes >= minimum, pearlUnits >= minimum, powderUnits >= minimum);
            if(goal==Goal.GOLD && task!=null && pearlUnits>=minimum) releaseTask(engine);
            if(c.world.getRegistryKey()!=World.NETHER || pack.count(Items.GOLD_INGOT)>0) lastGold=ticks;
            if (c.world.getRegistryKey() != World.NETHER && !potionRetryAfter.isEmpty()) potionRetryAfter.clear();
            if (goal == Goal.PICKUP && task != null && ticks - startedGoal >= 200) releaseTask(engine);
            if(c.world.getRegistryKey()==World.NETHER && goal==Goal.BARTER && c.currentScreen==null && ticks>=nextPotionPickup) {
                nextPotionPickup=ticks+10;
                potionRetryAfter.values().removeIf(expiry -> expiry <= ticks);
                var pickup = FireResistance.collectNearby(c, id -> !potionRetryAfter.containsKey(id));
                if(pickup!=null) {
                    potionRetryAfter.put(pickup.entityId(), ticks + 1200);
                    releaseTask(engine);
                    submit(engine,Goal.PICKUP,pickup);
                    nextPotionPickup=ticks+360;
                }
            }
            if(c.world.getRegistryKey()==World.NETHER && goal!=Goal.POTION && c.currentScreen==null && FireResistance.needed(c) &&
                    (goal!=Goal.BARTER || netherSafety.nearbyLava() || c.player.isOnFire() || c.player.isInLava())) {
                if(task!=null) releaseTask(engine);
                submit(engine,Goal.POTION,new FireResistance());
            }
            if (c.world.getRegistryKey() == World.NETHER && (goal == Goal.BARTER || goal == Goal.FORTRESS || goal == Goal.PICKUP)
                    && (c.player.getHealth() < 16 || c.player.getHungerManager().getFoodLevel() <= 16)
                    && adris.altoclef.util.helpers.StorageHelper.calculateInventoryFoodScore() < 12) {
                if (task != null) releaseTask(engine);
                submit(engine, Goal.RESTOCK, new DefaultGoToDimensionTask(Dimension.OVERWORLD));
            }
            if(c.world.getRegistryKey()==World.NETHER && goal==Goal.BARTER && task!=null && pearlUnits>=minimum &&
                    (pearlUnits>=target || (pack.count(Items.GOLD_INGOT)==0 && ticks-lastGold>150))) releaseTask(engine);
            if(c.world.getRegistryKey()==World.NETHER && goal==Goal.BARTER && task!=null && pearlUnits<minimum && ticks-lastGold>200 &&
                    !c.player.hasStatusEffect(net.minecraft.entity.effect.StatusEffects.FIRE_RESISTANCE) && !FireResistance.needed(c)) {
                releaseTask(engine);
                submit(engine,Goal.RESTOCK,new DefaultGoToDimensionTask(Dimension.OVERWORLD));
            }
            if(c.world.getRegistryKey()==World.NETHER && BeatMinecraftTask.getConfig().barterPearlsInsteadOfEndermanHunt &&
                    (goal==Goal.EXPEDITION || task==null)) {
                if(pearlUnits<minimum) {
                    // A gold trade works in any piglin habitat; it does not require finding a warped forest.
                    if(task!=null) releaseTask(engine);
                    submit(engine,Goal.BARTER,new TradeWithPiglinsTask(32,TaskCatalogue.getItemTarget("ender_pearl",target-eyes)));
                } else if(powderUnits<Math.min(target,pearlUnits)) {
                    if(task!=null) releaseTask(engine);
                    int rods=(Math.min(target,pearlUnits)-eyes-powder+1)/2;
                    submit(engine,Goal.FORTRESS,new CollectBlazeRodsTask(rods));
                } else {
                    if(task!=null) releaseTask(engine);
                    submit(engine,Goal.RESTOCK,new DefaultGoToDimensionTask(Dimension.OVERWORLD));
                }
            }
            if(!inEnd && c.world.getRegistryKey()==World.OVERWORLD && (lastEndDeath==null || knownPortal==null) &&
                    c.player.getInventory().count(Items.DIAMOND_PICKAXE)>0 && c.player.getArmor()>=15 &&
                    c.player.getHealth()>=14 && (goal==Goal.EXPEDITION || task==null)) {
                var inv=c.player.getInventory();
                if(inv.count(Items.BOW)==0 || RangedSupplies.arrows(inv)<(eyes>=minimum?16:48)) {
                    if(task!=null) releaseTask(engine);
                    boolean bow=inv.count(Items.BOW)==0;
                    submit(engine,bow?Goal.BOW:Goal.ARROWS,RangedSupplies.collect(bow?"bow":"arrow",bow?1:64));
                } else if(pearlUnits<minimum && inv.count(Items.GOLD_INGOT)<tradeReserve(pearlUnits)) {
                    if(task!=null) releaseTask(engine);
                    // The upstream smelter fills the input before adding fuel; never ask for more than one slot at a time.
                    submit(engine,Goal.GOLD,RangedSupplies.collect("gold_ingot",
                            Math.min(tradeReserve(pearlUnits),inv.count(Items.GOLD_INGOT)+32)));
                } else if(eyeRecipe == RecipePreparation.CRAFT) {
                    if(task!=null) releaseTask(engine);
                    submit(engine,Goal.EYES,RangedSupplies.collect("ender_eye",Math.min(target,Math.min(pearlUnits,powderUnits))));
                } else if((eyeRecipe == RecipePreparation.GATHER_PREREQUISITES || eyeRecipe == RecipePreparation.GATHER_INGREDIENTS) &&
                        inv.count(Items.FLINT_AND_STEEL)>0 && (pearlUnits>=minimum || inv.count(Items.WATER_BUCKET)>0) &&
                        adris.altoclef.util.helpers.StorageHelper.calculateInventoryFoodScore()>=48 &&
                        adris.altoclef.util.helpers.StorageHelper.getNumberOfThrowawayBlocks(engine)>=32) {
                    if(task!=null) releaseTask(engine);
                    submit(engine,Goal.ENTER_NETHER,new DefaultGoToDimensionTask(Dimension.NETHER));
                }
            }
            if(c.world.getRegistryKey()==World.OVERWORLD && lastEndDeath!=null && knownPortal==null && ticks%20==0) {
                knownPortal=StrongholdJourney.openNearSpawn(c);
                if(knownPortal==null && p.respawn()!=null && c.world.isChunkLoaded(p.respawn()))
                    knownPortal=StrongholdJourney.openNear(c,p.respawn());
            }
            // An activated ring stays open while the player gathers supplies outside the client's view.
            boolean recoveryPortal=c.world.getRegistryKey()==World.OVERWORLD && lastEndDeath!=null && knownPortal!=null;
            boolean needsTools = needsStoneTool(pack) && (goal != Goal.STRONGHOLD || !RecoverySupplies.canMakeStonePickaxe(pack));
            if (recoveryPortal && !rebuildEndKit && !knownPortal.isWithinDistance(c.player.getPos(), 128)
                    && (needsTools || c.player.getArmor() < 8
                        || adris.altoclef.util.helpers.StorageHelper.calculateInventoryFoodScore() < 12)) {
                rebuildEndKit = true;
                if (goal == Goal.STRONGHOLD && task != null) releaseTask(engine);
            }
            if(recoveryPortal && rebuildEndKit && c.currentScreen==null && task==null && EndBattle.equipRecovered(c)) return;
            if(c.world.getRegistryKey()==World.OVERWORLD && (goal==Goal.EXPEDITION || task==null ||
                    recoveryPortal && goal!=Goal.STRONGHOLD && goal!=Goal.RECOVERY_BLOCKS && goal!=Goal.RELOCATE)) {
                var inv=c.player.getInventory();
                boolean prepared=inv.count(Items.ENDER_EYE)>=12 && c.player.getArmor()>=15 && inv.count(Items.BOW)>0 &&
                        RangedSupplies.arrows(inv)>=16 && (inv.count(Items.DIAMOND_PICKAXE)>0 || inv.count(Items.IRON_PICKAXE)>0);
                if(prepared || recoveryPortal) {
                    if(task!=null) releaseTask(engine);
                    // Vanilla rebuilds the obsidian spawn platform and clears its first three blocks of headroom.
                    int battleBeds=RangedSupplies.arrows(inv)>=96?0:BeatMinecraftTask.getConfig().requiredBeds;
                    int requiredBeds=battleBeds+(BeatMinecraftTask.getConfig().placeSpawnNearEndPortal?1:0);
                    int beds=inv.main.stream().filter(s->s.getItem() instanceof BedItem).mapToInt(s->s.getCount()).sum();
                    Task refit=recoveryPortal && rebuildEndKit?RecoverySupplies.next(c):null;
                    if(recoveryPortal && !cacheChecked && portalChest!=null && p.respawn()!=null &&
                            portalChest.isWithinDistance(c.player.getPos(),32) && c.world.getBlockState(portalChest).isOf(Blocks.CHEST)) {
                        cacheChecked=true;submit(engine,Goal.RECOVERY_BLOCKS,new PortalCache(p.respawn(),true));
                    } else if(refit!=null) submit(engine,Goal.RECOVERY_BLOCKS,refit);
                    else if(recoveryPortal && inv.count(Items.DIRT)<16 && adris.altoclef.util.helpers.StorageHelper.getNumberOfThrowawayBlocks(engine)<16)
                        submit(engine,Goal.RECOVERY_BLOCKS,RecoverySupplies.bridge(c));
                    else if(!recoveryPortal && beds<requiredBeds) {
                        // Sheep and villages are on the surface. Mining tunnels can strand the wool search below them.
                        int surface=Math.max(c.world.getSeaLevel(),c.world.getTopY(net.minecraft.world.Heightmap.Type.WORLD_SURFACE,
                                c.player.getBlockX(),c.player.getBlockZ()));
                        Task supplies=c.player.getBlockY()<surface-12?
                                new adris.altoclef.tasks.movement.GetToYTask(surface):RangedSupplies.collect("bed",requiredBeds);
                        submit(engine,Goal.END_SUPPLIES,supplies);
                    }
                    else if(!recoveryPortal && adris.altoclef.util.helpers.StorageHelper.calculateInventoryFoodScore()<RecoverySupplies.END_FOOD_MINIMUM)
                        submit(engine,Goal.END_SUPPLIES,RecoverySupplies.prepareFood(inv));
                    else if(!recoveryPortal && adris.altoclef.util.helpers.StorageHelper.getNumberOfThrowawayBlocks(engine)<32)
                        submit(engine,Goal.END_SUPPLIES,new GetBuildingMaterialsTask(48));
                    else if(!recoveryPortal && portalChest==null && inv.count(Items.CHEST)==0)
                        submit(engine,Goal.END_SUPPLIES,RangedSupplies.collect("chest",1));
                    else if(!recoveryPortal && !skippedPumpkin && inv.count(Items.CARVED_PUMPKIN)==0)
                        submit(engine,Goal.PUMPKIN,RangedSupplies.collect("carved_pumpkin",1));
                    else {
                        rebuildEndKit=false;
                        submit(engine,Goal.STRONGHOLD,new StrongholdJourney(knownPortal,()->{
                        var v=proof;return v!=null && v.owner()==owner?v.respawn():null;
                        }));
                    }
                }
            }
            if(task!=null && goal==Goal.FOOD && ticks-startedGoal>600 &&
                    (CollectFoodTask.calculateFoodPotential(engine)>=12 ||
                    (ticks-startedGoal>=2400 && c.player.getHungerManager().getFoodLevel()>=12))) {
                // The expedition tree can cook raw ingredients while preparing its mining kit.
                provision=false;
                releaseTask(engine);
            }
            if(finishedTask && goal==Goal.EXPEDITION) {
                if(ticks-finishedAt>300) stop(c,Mode.PAUSED,"通关子任务已结束，尚未收到主世界胜利证据");
                return;
            }
            if(task==null) {
                if(bootstrap && needsStoneTool(pack) && c.world.getRegistryKey()==World.OVERWORLD) {
                    if (pack.count(Items.WOODEN_PICKAXE) > 0) {
                        submit(engine, Goal.TOOLS, new SatisfyMiningRequirementTask(MiningRequirement.STONE));
                    } else {
                        startWoodenPickaxe(engine, pack);
                    }
                } else if(provision && c.world.getRegistryKey()==World.OVERWORLD && CollectFoodTask.calculateFoodPotential(engine)<12) {
                    submit(engine,Goal.FOOD,new CollectFoodTask(12));
                } else {
                    submit(engine,Goal.EXPEDITION,new BeatMinecraftTask(engine));
                }
            }
            if(task!=null && engine.getUserTaskChain().getCurrentTask()!=task) {
                stop(c,Mode.PAUSED,"任务控制权已转移"); return;
            }
            if(ticks%40==0 && task!=null && engine.getTaskRunner().getCurrentTaskChain()!=null) {
                var chain=engine.getTaskRunner().getCurrentTaskChain();
                var active=chain.getTasks();
                String parents=active.stream().limit(Math.max(0,active.size()-1)).map(t->t.getClass().getSimpleName())
                        .collect(java.util.stream.Collectors.joining(" > "));
                String activity=chain.getName()+" / "+parents+(active.isEmpty()?"":" / "+active.get(active.size()-1));
                if(!activity.equals(lastActivity)) {LOG.info("Gamer task: {}",activity);lastActivity=activity;}
            }
        } catch(RuntimeException failure) {
            LOG.error("Survival task interrupted",failure);stop(c,Mode.PAUSED,"任务中断，详见游戏日志");
        }
    }
    private static boolean needsStoneTool(PlayerInventory inventory) {
        return inventory.count(Items.STONE_PICKAXE) + inventory.count(Items.IRON_PICKAXE) + inventory.count(Items.DIAMOND_PICKAXE) == 0;
    }
    private static boolean activeNetherPortalNearby(MinecraftClient client) {
        BlockPos center = client.player.getBlockPos();
        for (BlockPos pos : BlockPos.iterate(center.add(-8, -6, -8), center.add(8, 6, 8))) {
            if (client.world.isChunkLoaded(pos) && client.world.getBlockState(pos).isOf(Blocks.NETHER_PORTAL)) return true;
        }
        return false;
    }
    private void startWoodenPickaxe(AltoClef engine, PlayerInventory inventory) {
        // Carry enough raw wood for the recipe so the planks task does not target distant mineshafts.
        int planks = inventory.main.stream().filter(stack -> stack.isIn(net.minecraft.registry.tag.ItemTags.PLANKS))
                .mapToInt(net.minecraft.item.ItemStack::getCount).sum();
        int logs = inventory.main.stream().filter(stack -> stack.isIn(net.minecraft.registry.tag.ItemTags.LOGS))
                .mapToInt(net.minecraft.item.ItemStack::getCount).sum();
        int required = 3 + (inventory.count(Items.CRAFTING_TABLE) == 0 ? 4 : 0) + (inventory.count(Items.STICK) < 2 ? 2 : 0);
        if (planks + 4 * logs < required) {
            submit(engine, Goal.LOGS, RangedSupplies.collect("log", (required - planks + 3) / 4));
        } else {
            submit(engine, Goal.WOODEN_PICKAXE, RangedSupplies.collect("wooden_pickaxe", 1));
        }
    }
    private static int tradeReserve(int pearlEquivalents) {return Math.min(128,32+16*Math.max(0,14-pearlEquivalents));}

    private void submit(AltoClef engine,Goal selected,Task submitted) {
        task=submitted; goal=selected; startedGoal=ticks; finishedTask=false;
        progressWatch.reset(ticks);
        engine.runUserTask(submitted,() -> {
            if(task!=submitted || mode!=Mode.RUNNING) return;
            if(goal==Goal.TOOLS) bootstrap=false;
            if(goal==Goal.FOOD) provision=false;
            if(goal==Goal.END_COVER) endKitChecked=true;
            if(submitted instanceof StrongholdJourney journey) knownPortal=journey.knownPortal();
            finishedTask=true; finishedAt=ticks; task=null;
        });
        LOG.info("Selected {}",selected);
    }

    private void stop(MinecraftClient c,Mode next,String reason) {
        boolean owned=mode==Mode.RUNNING;
        mode=next;
        if(owned) {
            try {
                var engine=AltoClef.getInstance();
                releaseTask(engine);
                netherSafety.close(engine);
            }
            finally {c.options.pauseOnLostFocus=previousFocusPause;}
        }
        message(c,reason);
    }
    private void releaseTask(AltoClef engine) {
        Task old=task; task=null; finishedTask=false;
        if(old instanceof StrongholdJourney journey) knownPortal=journey.knownPortal();
        if(old!=null && engine.getUserTaskChain().getCurrentTask()==old) {
            engine.cancelUserTask();
            if(engine.getUserTaskChain().getCurrentTask()==old) engine.getUserTaskChain().setTask(null);
        }
    }
    private void reset(MinecraftClient c) {
        if(mode==Mode.RUNNING) stop(c,Mode.IDLE,"已释放角色控制");
        mode=Mode.IDLE; owner=null; proof=null; returned=null; task=null; knownPortal=null; lastEndDeath=null; portalChest=null;cacheChecked=false;
        bootstrap=false; provision=false; endKitChecked=false; rebuildEndKit=false; skippedPumpkin=false; pendingWorld=null;
        potionRetryAfter.clear();
    }
    private static void message(MinecraftClient c,String text) {
        LOG.info("MC AI Gamer: {}",text);
        if(c.player!=null) c.player.sendMessage(Text.literal("[MC AI Gamer] "+text),false);
    }
}
