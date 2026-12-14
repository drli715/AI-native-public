package org.ainative.gamer;

import org.ainative.strategy.modules.GameBehaviors.EquipmentChoice;
import org.ainative.strategy.modules.GameBehaviors.LootRecovery;
import org.ainative.strategy.modules.GameBehaviors.RecoveryMode;
import org.ainative.strategy.modules.GameBehaviors.SustainedUse;

import adris.altoclef.AltoClef;
import adris.altoclef.tasks.movement.GetToXZTask;
import adris.altoclef.tasks.resources.CollectBlockByOneTask;
import adris.altoclef.tasks.speedrun.KillEnderDragonWithBedsTask;
import adris.altoclef.tasksystem.Task;
import baritone.api.utils.input.Input;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import net.minecraft.block.Blocks;
import net.minecraft.client.MinecraftClient;
import net.minecraft.entity.EntityType;
import net.minecraft.entity.decoration.EndCrystalEntity;
import net.minecraft.entity.boss.dragon.EnderDragonEntity;
import net.minecraft.entity.boss.dragon.EnderDragonPart;
import net.minecraft.entity.boss.dragon.phase.PhaseType;
import net.minecraft.item.BedItem;
import net.minecraft.item.Items;
import net.minecraft.network.packet.c2s.play.PlayerMoveC2SPacket;
import net.minecraft.network.packet.c2s.play.UpdateSelectedSlotC2SPacket;
import net.minecraft.screen.slot.SlotActionType;
import net.minecraft.util.Hand;
import net.minecraft.util.hit.HitResult;
import net.minecraft.util.math.BlockPos;
import net.minecraft.util.math.Box;
import net.minecraft.util.math.Vec3d;
import net.minecraft.world.RaycastContext;
import net.minecraft.world.World;
import net.minecraft.world.Heightmap;
import org.slf4j.LoggerFactory;

/** Normal End combat. Bow shots originate at the player; dragon/crystal health is never modified here. */
final class EndBattle extends Task {
    private static final int[][] RING={{12,0},{8,10},{-8,10},{-12,0},{-8,-10},{8,-10}};
    private final Task beds=new KillEnderDragonWithBedsTask();
    private final Task building=new CollectBlockByOneTask.CollectEndStoneTask(48);
    private final Task mainland = new GetToXZTask(0, 0);
    private final Map<Integer,Integer> shots=new HashMap<>();
    private final Map<Integer,Integer> retryAt=new HashMap<>();
    private final DragonBreath breath = new DragonBreath();
    private final EndWaypoints rangedRoutes = new EndWaypoints();
    private final EndWaypoints crystalRoutes = new EndWaypoints();
    private BlockPos cap;
    private boolean previousPortalSetting, finishing, drawing;
    private int ticks, lastShot, drawStarted, sampleIndex, viewUntil, lastClearShot, cageStarted;
    private int pickupId=-1,pickupUntil,pickupCooldown;
    private int nextWater, refillAfter;
    private boolean healing,eating;
    private int eatSince, mealHunger, nextMealAttempt;
    private final Map<Integer,Integer> blockedArrows=new HashMap<>();
    private BlockPos shootingPosition;
    private BlockPos rangedStation;
    private ArcheryCover cover;
    private BlockPos coveredPosition;
    private int nextEdge, coverUnavailableUntil;
    private CageOpening cage;
    private BlockPos recovery;
    private final java.util.Map<Integer,Integer> blockedDrops=new java.util.HashMap<>();
    private int dropId=-1,dropSince;
    private final boolean hasOverworldSpawn;
    private PlatformReturn platformReturn;
    private int strandedTicks;
    EndBattle(BlockPos recovery,boolean hasOverworldSpawn) {this.recovery=recovery;this.hasOverworldSpawn=hasOverworldSpawn;}

    @Override protected void onStart() {
        var settings=AltoClef.getInstance().getExtraBaritoneSettings();
        previousPortalSetting=settings.isCanWalkOnEndPortal();
        settings.canWalkOnEndPortal(true);
    }
    @Override protected void onStop(Task next) {
        var c=MinecraftClient.getInstance();release(c);stopMeal(c);
        AltoClef.getInstance().getExtraBaritoneSettings().canWalkOnEndPortal(previousPortalSetting);
    }
    @Override protected boolean isEqual(Task other) {return other instanceof EndBattle;}
    @Override protected String toDebugString() {return "Fight dragon and enter its exit";}

    @Override protected Task onTick() {
        var c=MinecraftClient.getInstance();
        ticks++;
        if(c.player==null || c.world==null || c.world.getRegistryKey()!=World.END || c.currentScreen!=null) {
            release(c);return null;
        }
        Task escape = breath.retreat(c);
        if (escape != null) {release(c);stopMeal(c);setDebugState("Evading breath");return escape;}
        if (!c.world.isChunkLoaded(0, 0) || (recovery == null && Math.hypot(c.player.getX(), c.player.getZ()) > 60)) {
            release(c);
            stopMeal(c);
            setDebugState("Cross from the End arrival platform to the main island");
            return mainland;
        }
        if(!c.player.isUsingItem() && (equipPumpkin(c) || equipRecovered(c))) return null;
        if(recovery!=null) {
            if(platformReturn!=null) return platformReturn;
            if(hasOverworldSpawn && PlatformReturn.emptyAtSpawn(c)) {
                if(++strandedTicks>=400) platformReturn=PlatformReturn.find(c);
                if(platformReturn!=null) return platformReturn;
            } else strandedTicks=0;
            // Let the pathfinder finish the trip before rotating among individual drops.
            double distance = Math.hypot(recovery.getX()-c.player.getX(), recovery.getZ()-c.player.getZ());
            boolean inSearchArea = distance <= 16;
            Task retrieve = inSearchArea ? retrieveDrop(c) : null;
            switch (LootRecovery.choose(inSearchArea, retrieve != null, distance <= 12)) {
                case APPROACH -> { return new GetToXZTask(recovery.getX(), recovery.getZ()); }
                case RETRIEVE -> { return retrieve; }
                case FINISH_SEARCH -> recovery = null;
            }
        }
        if(cap==null) {
            for(int y=c.world.getTopY()-1;y>=c.world.getBottomY();y--) {
                var p=new BlockPos(0,y,0);
                if(c.world.getBlockState(p).isOf(Blocks.BEDROCK)) {cap=p;break;}
            }
            if(cap==null) return new GetToXZTask(0,0);
        }
        for(var p:BlockPos.iterate(cap.add(-3,-5,-3),cap.add(3,0,3))) {
            if(c.world.getBlockState(p).isOf(Blocks.END_PORTAL)) {
                release(c);setDebugState("Entering active exit portal");
                return new FountainCover.StandAt(p.up().toImmutable());
            }
        }
        if(shelterFromEnderman(c)) {setDebugState("Sheltering from an angry enderman");return null;}
        if(!drawing && ticks>=refillAfter && ticks%10==0 && refillBucket(c)) return null;
        EnderDragonEntity dragon=null;
        for(var e:c.world.getEntities()) if(e instanceof EnderDragonEntity d && d.isAlive()) {dragon=d;break;}
        if(dragon==null || dragon.getPhaseManager().getCurrent().getType()==PhaseType.DYING) {
            release(c);setDebugState("Waiting for the native fight");return new GetToXZTask(8,0);
        }
        var phase=dragon.getPhaseManager().getCurrent();
        boolean perch=phase.isSittingOrHovering() || phase.getType()==PhaseType.LANDING || phase.getType()==PhaseType.LANDING_APPROACH;
        boolean hasBeds=c.player.getInventory().main.stream().anyMatch(s->s.getItem() instanceof BedItem);
        var crystals=c.world.getEntitiesByType(EntityType.END_CRYSTAL,new Box(cap).expand(110),e->e.isAlive());
        if(finishing && dragon.getHealth()>125 && crystals.isEmpty() && hasBeds) finishing=false;
        if(!finishing && (dragon.getHealth()<=80 || !hasBeds)) {
            finishing=true;
            LoggerFactory.getLogger("mc_ai_gamer").info("Player-attributed final combat, boss health {}",dragon.getHealth());
        }
        var inv=c.player.getInventory();
        int arrows=RangedSupplies.arrows(inv);
        boolean canRegenerate = c.player.getHungerManager().getFoodLevel() >= 18;
        boolean canEat = ticks >= nextMealAttempt && inv.main.stream().anyMatch(EndBattle::mealFood);
        float health = c.player.getHealth();
        healing = RecoveryMode.choose(canRegenerate || canEat, health >= 17, health <= 13, healing) == RecoveryMode.RECOVER;
        if(healing && Math.hypot(c.player.getX()-cap.getX(),c.player.getZ()-cap.getZ())<24) {
            release(c);stopMeal(c);setDebugState("Retreat to recover health");return rangedStation(c);
        }
        if(meal(c)) {setDebugState("Eat to restore survival regeneration");return null;}
        if(healing) {release(c);setDebugState("Recover health outside the landing area");return rangedStation(c);}
        if(inv.count(Items.BOW)>0 && arrows<12 && ticks>=pickupCooldown) {
            Task pickup=recoverArrow(c);
            if(pickup!=null) {release(c);setDebugState("Retrieve a recoverable arrow");return pickup;}
        }
        boolean canShoot=inv.count(Items.BOW)>0 && arrows>0;
        boolean rangedFinish=finishing && crystals.isEmpty() && canShoot;
        if(rangedFinish && (inv.count(Items.DIAMOND_PICKAXE)>0 || inv.count(Items.IRON_PICKAXE)>0)) {
            if(rangedStation==null) rangedStation(c);
            if(cover==null && ticks%10==0) cover=ArcheryCover.find(c,rangedStation);
            if(cover!=null && !cover.isFinished()) {release(c);return cover;}
            if(cover!=null && cover.station()!=null) {
                var station=cover.station();
                var feet=c.player.getBlockPos();
                if (!rangedRoutes.available(c, coveredPosition) || (feet.equals(coveredPosition) && ticks >= nextEdge)) {
                    var delta=dragon.head.getPos().subtract(Vec3d.ofCenter(station));
                    coveredPosition=Math.abs(delta.x)>Math.abs(delta.z)?station.add(delta.x>0?1:-1,0,0):station.add(0,0,delta.z>0?1:-1);
                    nextEdge=ticks+50;
                }
                if (!isUnderCover(station, feet) && coverWaypoint(c) != null) {
                    release(c);return rangedStation(c);
                }
            }
        }
        if(rangedFinish && Math.hypot(c.player.getX()-cap.getX(),c.player.getZ()-cap.getZ())<24) {
            release(c);setDebugState("Leave the landing area for a clear bow shot");
            return rangedStation(c);
        }
        if(cage!=null && (cage.isFinished() || crystals.stream().noneMatch(e->e.getId()==cage.crystalId))) cage=null;
        if(building.isActive() && !building.isFinished()) {release(c);return building;}
        if(cage!=null && ticks-cageStarted>900) {cage=null;lastClearShot=ticks+400;shootingPosition=null;}
        if(canShoot && (!perch || finishing)) {
            var eye=c.player.getEyePos(); Shot best=null; double nearest=Double.POSITIVE_INFINITY;
            for(var crystal:crystals) {
                double dist=eye.distanceTo(crystal.getBoundingBox().getCenter());
                if(dist<14 || dist>nearest || retryAt.getOrDefault(crystal.getId(),0)>ticks) continue;
                Shot candidate=crystalShot(c,crystal,eye.add(0,-.1,0));
                if(candidate!=null) {best=candidate;nearest=dist;}
            }
            if (best==null && rangedFinish && !perch) {
                best = dragonShot(c, eye, dragon, dragon.head);
                if (best == null) {
                    for (var part : dragon.getBodyParts()) {
                        if (part.name.equals("body")) { best = dragonShot(c, eye, dragon, part); break; }
                    }
                }
            }
            if(best!=null) {lastClearShot=ticks;setDebugState("Ranged attack");shoot(c,best);return null;}
            if (rangedFinish && drawing && ticks - drawStarted < 65) {
                setDebugState("Keep the bow drawn until the flight path clears");
                return null;
            }
            if(!crystals.isEmpty() && !(perch && dragon.head.getBoundingBox().squaredMagnitude(eye)<12)) {
                if(cage!=null) {release(c);setDebugState("Opening one firing slit");return cage;}
                if(ticks-lastClearShot>200) {
                    for(var crystal:crystals) {
                        var opening=CageOpening.find(c,crystal);
                        if(opening!=null) {
                            release(c);
                            if(inv.count(Items.END_STONE)+inv.count(Items.COBBLESTONE)+inv.count(Items.NETHERRACK)<32) return building;
                            cage=opening;cageStarted=ticks;lastClearShot=ticks;return cage;
                        }
                    }
                }
                release(c);setDebugState("Finding a clear firing angle");
                return firingPosition(c,crystals);
            }
        }
        release(c);
        if(rangedFinish) {
            if (DragonStrike.tryMelee(c)) {setDebugState("Striking with the player weapon");return null;}
            setDebugState("Cover the landing area with the bow");
            return rangedStation(c);
        }
        if(!finishing && hasBeds) {
            if(DragonBreath.unsafe(c,cap)) return rangedStation(c);
            setDebugState("Bed phase");return beds;
        }
        if(DragonStrike.tryMelee(c)) {setDebugState("Striking with the player weapon");return null;}
        if(perch) {
            BlockPos position = strikePosition(c, dragon);
            if (DragonBreath.unsafe(c, position)) return rangedStation(c);
            setDebugState("Closing on the perched head");
            return new FountainCover.StandAt(position);
        }
        setDebugState("Waiting for a clear shot or perch");
        int[] view=RING[(ticks/160)%RING.length];
        return new GetToXZTask(view[0],view[1]);
    }

    private static boolean mealFood(net.minecraft.item.ItemStack stack) {
        var food=stack.getItem().getFoodComponent();
        return food!=null && food.getHunger()>=2 && food.getStatusEffects().isEmpty();
    }
    private boolean meal(MinecraftClient c) {
        var p=c.player;
        var hunger = p.getHungerManager();
        if (eating) {
            boolean interrupted = !p.isUsingItem() || !p.getActiveItem().isFood();
            if (SustainedUse.choose(interrupted, !hunger.isNotFull(), ticks-eatSince >= 48) == SustainedUse.CONTINUE_USE) {
                AltoClef.getInstance().getInputControls().hold(Input.CLICK_RIGHT);
                return true;
            }
            stopMeal(c);
            if (hunger.getFoodLevel() <= mealHunger) nextMealAttempt = ticks + 30;
        }
        if (ticks < nextMealAttempt || !hunger.isNotFull() || (p.getHealth()>=17 && hunger.getFoodLevel()>=16)) return false;
        if(p.isUsingItem() && p.getActiveItem().isFood()) return true;
        release(c);
        // A swap changes which stack appears first in the inventory handler. Use acceptable food already held.
        if (mealFood(p.getMainHandStack())) {
            mealHunger = hunger.getFoodLevel();
            eating = c.interactionManager.interactItem(p, Hand.MAIN_HAND).isAccepted();
            if (eating) AltoClef.getInstance().getInputControls().hold(Input.CLICK_RIGHT);
            else nextMealAttempt = ticks + 30;
            eatSince = ticks;
            return eating;
        }
        var inv=p.getInventory();
        for(var slot:p.playerScreenHandler.slots) {
            if(slot.inventory!=inv || slot.getIndex()>=36 || !mealFood(slot.getStack())) continue;
            if(slot.getIndex()<9) inv.selectedSlot=slot.getIndex();
            else c.interactionManager.clickSlot(0,slot.id,inv.selectedSlot,SlotActionType.SWAP,p);
            return true;
        }
        return false;
    }
    private void stopMeal(MinecraftClient c) {
        if(!eating) return;
        AltoClef.getInstance().getInputControls().release(Input.CLICK_RIGHT);eating=false;
        if(c.player!=null && c.interactionManager!=null && c.player.isUsingItem() && c.player.getActiveItem().isFood())
            c.interactionManager.stopUsingItem(c.player);
    }
    private Task rangedStation(MinecraftClient c) {
        BlockPos covered = coverWaypoint(c);
        if (covered != null) return rangedRoutes.walk(c, covered);
        if (!openWaypoint(c, rangedStation)) {
            BlockPos best=null;double nearest=Double.POSITIVE_INFINITY;
            for(int[] offset:RING) {
                int x=cap.getX()+3*offset[0],z=cap.getZ()+3*offset[1];
                if(!c.world.isChunkLoaded(x>>4,z>>4)) continue;
                int y=c.world.getTopY(Heightmap.Type.MOTION_BLOCKING,x,z);
                var pos=new BlockPos(x,y,z);
                if(Math.abs(y-cap.getY())>10 || !openWaypoint(c,pos)) continue;
                double distance=c.player.squaredDistanceTo(Vec3d.ofBottomCenter(pos));
                if(distance<nearest) {best=pos;nearest=distance;}
            }
            rangedStation=best;
        }
        return rangedStation==null?null:rangedRoutes.walk(c,rangedStation);
    }
    private boolean openWaypoint(MinecraftClient c, BlockPos position) {
        if (!rangedRoutes.available(c, position)) return false;
        BlockPos station = cover == null ? null : cover.station();
        return station == null || Math.abs(station.getX() - position.getX()) > 3 || Math.abs(station.getZ() - position.getZ()) > 3;
    }
    private BlockPos coverWaypoint(MinecraftClient c) {
        if (cover == null || cover.station() == null || ticks < coverUnavailableUntil) return null;
        BlockPos station = cover.station();
        BlockPos preferred = healing ? station : coveredPosition;
        if (rangedRoutes.available(c, preferred)) return preferred;
        if (rangedRoutes.available(c, station)) return station;
        for (var position : BlockPos.iterate(station.add(-1, 0, -1), station.add(1, 0, 1))) {
            if (rangedRoutes.available(c, position)) return position.toImmutable();
        }
        coverUnavailableUntil = ticks + 160;
        return null;
    }
    private static boolean isUnderCover(BlockPos station, BlockPos feet) {
        return feet.getY()==station.getY() && Math.abs(feet.getX()-station.getX())<=1 && Math.abs(feet.getZ()-station.getZ())<=1;
    }
    private boolean refillBucket(MinecraftClient c) {
        var p=c.player;var inv=p.getInventory();
        if(inv.count(Items.WATER_BUCKET)>0 || inv.count(Items.BUCKET)==0 || p.isUsingItem() || !p.isOnGround()) return false;
        var here=p.getBlockPos();
        for(var pos:BlockPos.iterate(here.add(-4,-2,-4),here.add(4,2,4))) {
            var fluid=c.world.getFluidState(pos);
            if(!fluid.isIn(net.minecraft.registry.tag.FluidTags.WATER) || !fluid.isStill()) continue;
            var aim=Vec3d.ofCenter(pos);var delta=aim.subtract(p.getEyePos());
            if(delta.lengthSquared()>18) continue;
            var hit=c.world.raycast(new RaycastContext(p.getEyePos(),aim,RaycastContext.ShapeType.OUTLINE,RaycastContext.FluidHandling.SOURCE_ONLY,p));
            if(hit.getType()!=HitResult.Type.BLOCK || !hit.getBlockPos().equals(pos)) continue;
            if(!p.getMainHandStack().isOf(Items.BUCKET)) {
                for(var slot:p.playerScreenHandler.slots) if(slot.inventory==inv && slot.getStack().isOf(Items.BUCKET)) {
                    if(slot.getIndex()<9) inv.selectedSlot=slot.getIndex();
                    else c.interactionManager.clickSlot(0,slot.id,inv.selectedSlot,SlotActionType.SWAP,p);
                    return true;
                }
            }
            p.setYaw((float)Math.toDegrees(-Math.atan2(delta.x,delta.z)));
            p.setPitch((float)Math.toDegrees(-Math.atan2(delta.y,Math.hypot(delta.x,delta.z))));
            c.getNetworkHandler().sendPacket(new PlayerMoveC2SPacket.LookAndOnGround(p.getYaw(),p.getPitch(),p.isOnGround()));
            c.interactionManager.interactItem(p,Hand.MAIN_HAND);return true;
        }
        return false;
    }
    private boolean shelterFromEnderman(MinecraftClient c) {
        var p=c.player;
        if(!p.isOnGround() || c.world.getEntitiesByClass(net.minecraft.entity.mob.EndermanEntity.class,
                p.getBoundingBox().expand(9,4,9),e->e.isAlive() && e.isAngry()).isEmpty()) return false;
        refillAfter = ticks + 80;
        BlockPos station = cover == null ? null : cover.station();
        BlockPos feet = p.getBlockPos();
        if (p.isTouchingWater() || (station != null && isUnderCover(station, feet)) || ticks < nextWater
                || p.getInventory().count(Items.WATER_BUCKET)<2 || !c.world.isAir(feet)) return false;
        release(c);p.setPitch(89);
        if(!p.getMainHandStack().isOf(Items.WATER_BUCKET)) {
            var inv=p.getInventory();
            for(var slot:p.playerScreenHandler.slots) if(slot.inventory==inv && slot.getStack().isOf(Items.WATER_BUCKET)) {
                if(slot.getIndex()<9) inv.selectedSlot=slot.getIndex();
                else c.interactionManager.clickSlot(0,slot.id,inv.selectedSlot,SlotActionType.SWAP,p);
                break;
            }
            return true;
        }
        c.getNetworkHandler().sendPacket(new PlayerMoveC2SPacket.LookAndOnGround(p.getYaw(),p.getPitch(),p.isOnGround()));
        c.interactionManager.interactItem(p,Hand.MAIN_HAND);
        nextWater=ticks+10;
        return true;
    }
    private Task retrieveDrop(MinecraftClient c) {
        var inv=c.player.getInventory();
        if(inv.getEmptySlot()<0) return null;
        if(dropId>=0 && ticks-dropSince>=120) {blockedDrops.put(dropId,ticks+240);dropId=-1;}
        boolean lacksBlocks=inv.count(Items.COBBLESTONE)+inv.count(Items.END_STONE)+inv.count(Items.DIRT)<8;
        int bestId=-1;double score=Double.POSITIVE_INFINITY;
        BlockPos best=null;
        var drops=c.world.getEntitiesByType(EntityType.ITEM,new Box(recovery).expand(32),e->e.isAlive());
        for(var item:drops) {
            if(blockedDrops.getOrDefault(item.getId(),0)>ticks) continue;
            var stack=item.getStack();
            int priority=4;
            if(lacksBlocks && (stack.isOf(Items.COBBLESTONE)||stack.isOf(Items.END_STONE)||stack.isOf(Items.DIRT))) priority=0;
            else if(stack.getItem() instanceof net.minecraft.item.PickaxeItem || stack.getItem() instanceof net.minecraft.item.ArmorItem ||
                    stack.getItem() instanceof net.minecraft.item.SwordItem) priority=1;
            else if(stack.isFood() || stack.isOf(Items.BOW) || stack.getItem() instanceof net.minecraft.item.ArrowItem || stack.getItem() instanceof BedItem) priority=2;
            var at=item.getBlockPos();
            for(var p:BlockPos.iterate(at.add(-1,-1,-1),at.add(1,0,1))) {
                if(!c.world.getBlockState(p).getCollisionShape(c.world,p).isEmpty() ||
                        !c.world.getBlockState(p.up()).getCollisionShape(c.world,p.up()).isEmpty() ||
                        c.world.getBlockState(p.down()).getCollisionShape(c.world,p.down()).isEmpty()) continue;
                // Items at a platform edge can be in the air cell across the edge; approach from a supported cell.
                if(Math.abs(p.getX()+.5-item.getX())>1.29 || Math.abs(p.getZ()+.5-item.getZ())>1.29) continue;
                double value=priority*20+c.player.getPos().distanceTo(Vec3d.ofBottomCenter(p))+.5*Math.abs(p.getY()-c.player.getY());
                if(value<score) {score=value;best=p.toImmutable();bestId=item.getId();}
            }
        }
        if(best==null) return null;
        if(dropId!=bestId) {dropId=bestId;dropSince=ticks;}
        setDebugState("Recover equipment from supported ground");
        return new FountainCover.StandAt(best);
    }

    private BlockPos strikePosition(MinecraftClient c,EnderDragonEntity dragon) {
        var head=dragon.head.getBoundingBox();
        var center=BlockPos.ofFloored(head.getCenter());
        if(Math.hypot(center.getX(),center.getZ())>12) return cap.up();
        BlockPos best=cap.up();double score=Double.POSITIVE_INFINITY;
        for(var p:BlockPos.iterate(center.add(-3,-3,-3),center.add(3,1,3))) {
            var eye=Vec3d.ofBottomCenter(p).add(0,1.62,0);
            double reach=head.squaredMagnitude(eye);
            if (reach > 7.5 || !EndWaypoints.standingSpace(c, p) || DragonBreath.unsafe(c, p)) continue;
            double value=c.player.squaredDistanceTo(Vec3d.ofBottomCenter(p))+.25*reach;
            if(value<score) {score=value;best=p.toImmutable();}
        }
        return best;
    }
    private static boolean equipPumpkin(MinecraftClient c) {
        var p=c.player;var inv=p.getInventory();
        if(!shouldEquip(p.getEquippedStack(net.minecraft.entity.EquipmentSlot.HEAD), Items.CARVED_PUMPKIN, true) ||
                inv.count(Items.CARVED_PUMPKIN)==0 || p.currentScreenHandler!=p.playerScreenHandler) return false;
        for(var slot:p.playerScreenHandler.slots) if(slot.inventory==inv && slot.getStack().isOf(Items.CARVED_PUMPKIN)) {
            if(slot.getIndex()>=9) c.interactionManager.clickSlot(0,slot.id,inv.selectedSlot,SlotActionType.SWAP,p);
            else c.interactionManager.clickSlot(0,5,slot.getIndex(),SlotActionType.SWAP,p);
            return true;
        }
        return false;
    }
    static boolean equipRecovered(MinecraftClient c) {
        var inv=c.player.getInventory();
        for(var slot:c.player.playerScreenHandler.slots) {
            if(slot.inventory!=inv || slot.getIndex()>=36) continue;
            var stack=slot.getStack();
            if(stack.getItem() instanceof net.minecraft.item.ArmorItem armor && shouldEquip(c.player.getEquippedStack(armor.getSlotType()), armor, false)) {
                c.interactionManager.clickSlot(0,slot.id,0,SlotActionType.QUICK_MOVE,c.player);return true;
            }
            if(stack.isOf(Items.SHIELD) && shouldEquip(c.player.getOffHandStack(), Items.SHIELD, false)) {
                c.interactionManager.clickSlot(0,slot.id,40,SlotActionType.SWAP,c.player);return true;
            }
        }
        return false;
    }
    private static boolean shouldEquip(net.minecraft.item.ItemStack current, net.minecraft.item.Item wanted, boolean replace) {
        return EquipmentChoice.choose(current.isEmpty(), current.isOf(wanted), replace) != EquipmentChoice.KEEP;
    }

    private Task recoverArrow(MinecraftClient c) {
        var arrows=c.world.getEntitiesByClass(net.minecraft.entity.projectile.PersistentProjectileEntity.class,c.player.getBoundingBox().expand(45,6,45),
                a->(a instanceof net.minecraft.entity.projectile.ArrowEntity || a instanceof net.minecraft.entity.projectile.SpectralArrowEntity) &&
                        a.isAlive() && a.age>30 && blockedArrows.getOrDefault(a.getId(),0)<=ticks &&
                        a.pickupType==net.minecraft.entity.projectile.PersistentProjectileEntity.PickupPermission.ALLOWED &&
                        a.getPos().squaredDistanceTo(a.prevX,a.prevY,a.prevZ)<.0001);
        var best=arrows.stream().filter(a->Math.abs(c.world.getTopY(Heightmap.Type.MOTION_BLOCKING,a.getBlockX(),a.getBlockZ())-a.getY())<2)
                .min(java.util.Comparator.comparingDouble(c.player::squaredDistanceTo));
        if(best.isEmpty()) {pickupId=-1;pickupCooldown=ticks+20;return null;}
        var arrow=best.get();
        if(pickupId!=arrow.getId()) {pickupId=arrow.getId();pickupUntil=ticks+60+(int)(6*c.player.distanceTo(arrow));}
        if(ticks>=pickupUntil) {blockedArrows.put(pickupId,ticks+600);pickupCooldown=ticks+20;pickupId=-1;return null;}
        return new FountainCover.StandAt(arrow.getBlockPos());
    }

    private record Shot(int id,Vec3d direction) {}
    private static Shot dragonShot(MinecraftClient c, Vec3d eye, EnderDragonEntity dragon, EnderDragonPart part) {
        if (part.squaredDistanceTo(c.player) >= 60 * 60) return null;
        Vec3d velocity = part.getPos().subtract(new Vec3d(part.prevX, part.prevY, part.prevZ));
        if (velocity.lengthSquared() > 4) velocity = Vec3d.ZERO;
        var box = part.getBoundingBox();
        return trajectory(c, eye.add(0, -.1, 0), dragon.getId(), box.getCenter(), velocity, box);
    }
    private static Shot crystalShot(MinecraftClient c,EndCrystalEntity crystal,Vec3d eye) {
        var box=crystal.getBoundingBox();
        Vec3d center=box.getCenter();
        for(double[] offset:CRYSTAL_POINTS) {
            var shot=trajectory(c,eye,crystal.getId(),center.add(offset[0],offset[1],offset[2]),Vec3d.ZERO,box);
            if(shot!=null) return shot;
        }
        return null;
    }
    private static final double[][] CRYSTAL_POINTS={{0,.5,0},{.7,.65,.7},{.7,.65,-.7},{-.7,.65,.7},{-.7,.65,-.7}};

    private Task firingPosition(MinecraftClient c,List<EndCrystalEntity> crystals) {
        if (ticks < viewUntil && crystalRoutes.available(c, shootingPosition) && !shootingPosition.equals(c.player.getBlockPos()))
            return crystalRoutes.walk(c, shootingPosition);
        // Search incrementally; do not run a full island visibility scan inside one client tick.
        for(int i=0;i<5;i++) {
            int index=sampleIndex++ & Integer.MAX_VALUE;
            var crystal=crystals.get(index%crystals.size());
            int angle=(index/crystals.size())%16;
            int radius=FIRING_RADII[(index/(16*crystals.size()))%FIRING_RADII.length];
            int x=(int)Math.floor(crystal.getX()+radius*Math.cos(angle*Math.PI/8));
            int z=(int)Math.floor(crystal.getZ()+radius*Math.sin(angle*Math.PI/8));
            if(!c.world.isChunkLoaded(x>>4,z>>4)) continue;
            int y=c.world.getTopY(Heightmap.Type.MOTION_BLOCKING,x,z);
            BlockPos p=new BlockPos(x,y,z);
            if(y<45 || y>110 || p.isWithinDistance(c.player.getPos(),4) || !crystalRoutes.available(c,p)) continue;
            boolean nearCrystal=crystals.stream().anyMatch(e->p.isWithinDistance(e.getPos(),15));
            if(nearCrystal || crystalShot(c,crystal,Vec3d.ofBottomCenter(p).add(0,1.52,0))==null) continue;
            shootingPosition=p;viewUntil=ticks+360;
            return crystalRoutes.walk(c,p);
        }
        int[] view=RING[(ticks/200)%RING.length];
        return new GetToXZTask(view[0],view[1]);
    }

    private static final int[] FIRING_RADII={32,55,78,98,112};
    private static Vec3d launchVelocity(Vec3d origin,Vec3d target,Vec3d motion,double t) {
        double travel=(1-Math.pow(.99,t))/.01;
        return target.add(motion.multiply(Math.min(t,14))).subtract(origin).add(0,5*(t-travel),0).multiply(1/travel);
    }
    private static Shot trajectory(MinecraftClient c,Vec3d origin,int id,Vec3d target,Vec3d velocity,Box hitbox) {
        // Solve both full-draw trajectories: a high arc can enter a cage through its roof.
        boolean above=true;
        for(int sample=1;sample<=125;sample++) {
            boolean nextAbove=launchVelocity(origin,target,velocity,sample).lengthSquared()>9;
            if(nextAbove==above) continue;
            double low=Math.max(.05,sample-1),high=sample;
            for(int i=0;i<8;i++) {
                double mid=(low+high)/2;
                if((launchVelocity(origin,target,velocity,mid).lengthSquared()>9)==above) low=mid;else high=mid;
            }
            above=nextAbove;
            double t=(low+high)/2;
            var lead=target.add(velocity.multiply(Math.min(t,14)));
            Vec3d dir=launchVelocity(origin,target,velocity,t).normalize(), pos=origin, step=dir.multiply(3);
            Box predicted=hitbox.offset(lead.subtract(target));
            for(int i=0;i<Math.ceil(t)+2;i++) {
                Vec3d next=pos.add(step);
                var block=c.world.raycast(new RaycastContext(pos,next,RaycastContext.ShapeType.COLLIDER,
                        RaycastContext.FluidHandling.NONE,c.player));
                var contact=predicted.raycast(pos,next);
                if(contact.isPresent() && (block.getType()==HitResult.Type.MISS ||
                        pos.squaredDistanceTo(contact.get())<pos.squaredDistanceTo(block.getPos()))) return new Shot(id,dir);
                if(block.getType()!=HitResult.Type.MISS) break;
                pos=next;step=step.multiply(.99).add(0,-.05,0);
            }
        }
        return null;
    }
    private void shoot(MinecraftClient c,Shot shot) {
        if(ticks-lastShot<4 || (c.player.isUsingItem() && !drawing)) return;
        var inv=c.player.getInventory();
        if(!c.player.getMainHandStack().isOf(Items.BOW)) {
            for(var slot:c.player.playerScreenHandler.slots) if(slot.inventory==inv && slot.getStack().isOf(Items.BOW)) {
                if(slot.getIndex()<9) inv.selectedSlot=slot.getIndex();
                else c.interactionManager.clickSlot(0,slot.id,inv.selectedSlot,SlotActionType.SWAP,c.player);
                return;
            }
            return;
        }
        var d=shot.direction();
        float yaw=(float)Math.toDegrees(-Math.atan2(d.x,d.z));
        float pitch=(float)Math.toDegrees(-Math.atan2(d.y,Math.hypot(d.x,d.z)));
        c.player.setYaw(yaw);c.player.setPitch(pitch);
        if(!drawing || !c.player.isUsingItem()) {
            c.options.useKey.setPressed(true);
            c.interactionManager.interactItem(c.player,Hand.MAIN_HAND); drawing=true;drawStarted=ticks;return;
        }
        if(c.player.getItemUseTime()<20) return;
        c.getNetworkHandler().sendPacket(new PlayerMoveC2SPacket.LookAndOnGround(yaw,pitch,c.player.isOnGround()));
        c.options.useKey.setPressed(false);
        c.interactionManager.stopUsingItem(c.player);
        drawing=false;lastShot=ticks;
        if(shots.merge(shot.id(),1,Integer::sum)%3==0) retryAt.put(shot.id(),ticks+200);
    }
    private void release(MinecraftClient c) {
        if(!drawing) return;
        c.options.useKey.setPressed(false);
        if(c.player!=null && c.getNetworkHandler()!=null && c.player.isUsingItem() && c.player.getActiveItem().isOf(Items.BOW)) {
            // Switching away cancels a partial draw instead of firing it into cover or while pausing.
            int slot=c.player.getInventory().selectedSlot;
            c.getNetworkHandler().sendPacket(new UpdateSelectedSlotC2SPacket((slot+1)%9));
            c.player.clearActiveItem();
            c.getNetworkHandler().sendPacket(new UpdateSelectedSlotC2SPacket(slot));
        }
        drawing=false;
    }
}
