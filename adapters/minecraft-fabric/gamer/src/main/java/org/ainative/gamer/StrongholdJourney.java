package org.ainative.gamer;

import org.ainative.strategy.modules.GameBehaviors.WaypointPursuit;

import adris.altoclef.AltoClef;
import adris.altoclef.tasks.misc.SleepThroughNightTask;
import adris.altoclef.util.helpers.WorldHelper;
import adris.altoclef.tasks.movement.GetToXZTask;
import adris.altoclef.tasks.movement.GetToYTask;
import adris.altoclef.tasks.movement.LocateStrongholdCoordinatesTask;
import adris.altoclef.tasksystem.Task;
import java.util.Optional;
import java.util.function.Supplier;
import net.minecraft.block.Blocks;
import net.minecraft.block.BlockState;
import net.minecraft.block.EndPortalFrameBlock;
import net.minecraft.client.MinecraftClient;
import net.minecraft.item.BedItem;
import net.minecraft.item.Items;
import net.minecraft.item.PickaxeItem;
import net.minecraft.registry.tag.BlockTags;
import net.minecraft.screen.slot.SlotActionType;
import net.minecraft.util.Hand;
import net.minecraft.util.hit.HitResult;
import net.minecraft.util.math.BlockPos;
import net.minecraft.util.math.Direction;
import net.minecraft.util.math.Vec3d;
import net.minecraft.world.RaycastContext;
import net.minecraft.world.Heightmap;
import net.minecraft.world.World;
import net.minecraft.world.chunk.ChunkStatus;

/** Travel on the overworld with an eye-derived estimate; discover the actual frame ring in loaded chunks. */
final class StrongholdJourney extends Task {
    private LocateStrongholdCoordinatesTask triangulate=new LocateStrongholdCoordinatesTask(14);
    private final Supplier<BlockPos> respawn;
    private PortalBed spawnBed;
    private PortalCache cache;
    private final SleepThroughNightTask sleep=new SleepThroughNightTask();
    private static final int[][] SEARCH={{0,0},{64,0},{0,64},{-64,0},{0,-64},{96,96},{-96,96},{-96,-96},{96,-96}};
    private BlockPos estimate,center;
    private BlockPos dryApproach;
    private BlockPos tunnelStep;
    private double closestApproach = Double.POSITIVE_INFINITY;
    private int lastApproachProgress;
    private double lowestDescent = Double.POSITIVE_INFINITY;
    private int lastDescentProgress;
    private int ticks,scan,waypoint,dwell,interactAfter;
    private boolean bedReady,restock,oldPortalSetting,spawnerChecked;
    private boolean descending, descended;

    StrongholdJourney(BlockPos known,Supplier<BlockPos> respawn) {center=known;this.respawn=respawn;}
    BlockPos knownPortal() {return center;}
    @Override protected void onStart() {
        var settings=AltoClef.getInstance().getExtraBaritoneSettings();
        oldPortalSetting=settings.isCanWalkOnEndPortal();settings.canWalkOnEndPortal(true);
    }
    @Override protected void onStop(Task next) {
        AltoClef.getInstance().getExtraBaritoneSettings().canWalkOnEndPortal(oldPortalSetting);
    }
    @Override public boolean isFinished() {return restock;}
    @Override protected boolean isEqual(Task other) {return other instanceof StrongholdJourney;}
    @Override protected String toDebugString() {return "Locate, open and enter the stronghold portal";}

    @Override protected Task onTick() {
        ticks++;
        var c=MinecraftClient.getInstance();
        if(c.player==null || c.world==null || c.world.getRegistryKey()!=World.OVERWORLD) return null;
        if(center==null && WorldHelper.canSleep() && c.world.isSkyVisible(c.player.getBlockPos().up()) &&
                c.player.getInventory().main.stream().anyMatch(s->s.getItem() instanceof BedItem)) {
            setDebugState("Rest before surface travel");return sleep;
        }
        if(center==null) center=scanChunk(c);
        if(center==null) {
            if(estimate==null) {
                Optional<?> known=triangulate.getStrongholdCoordinates();
                if(known.orElse(null) instanceof BlockPos pos) estimate=pos.toImmutable();
                else {setDebugState("Measuring eye trajectories");return triangulate;}
            }
            stowEye(c);
            int[] offset=SEARCH[waypoint];
            int x=estimate.getX()+offset[0],z=estimate.getZ()+offset[1];
            if(Math.hypot(c.player.getX()-x,c.player.getZ()-z)<8 && ++dwell>=100) {
                dwell=0;
                if(++waypoint==SEARCH.length) {
                    waypoint=0;estimate=null;triangulate=new LocateStrongholdCoordinatesTask(14);
                }
            }
            setDebugState("Travel on surface to eye estimate "+x+", "+z);
            return new GetToXZTask(x,z);
        }
        if (c.player.getInventory().main.stream().noneMatch(stack -> stack.getItem() instanceof PickaxeItem)
                && RecoverySupplies.canMakeStonePickaxe(c.player.getInventory())) {
            return RangedSupplies.collect("stone_pickaxe", 1);
        }
        if (dryApproach != null && !dryApproach.equals(c.player.getBlockPos())) {
            stowEye(c);
            setDebugState("Reach dry ground before descending to the portal");
            return new FountainCover.StandAt(dryApproach);
        }
        dryApproach = null;
        if (descending) {
            if (c.player.getY() > center.getY() + 12) {
                stowEye(c);
                double height = c.player.getY();
                if (height + 3 < lowestDescent) {lowestDescent = height; lastDescentProgress = ticks;}
                if (height < c.world.getSeaLevel() - 16
                        && (tunnelStep != null || ticks - lastDescentProgress >= 900)) {
                    Task tunnel = tunnelTowardPortal(c);
                    if (tunnel != null) {setDebugState("Open a downward passage toward the portal room");return tunnel;}
                    lastDescentProgress = ticks;
                }
                return new GetToYTask(center.getY() + 12);
            }
            descending = false;
            descended = true;
        }
        if (!descended && c.world.isChunkLoaded(center) && c.player.getY() <= center.getY() + 12) descended = true;
        if (!c.world.isChunkLoaded(center)) {
            stowEye(c);
            return descended ? new FountainCover.StandAt(center.north(2)) : new GetToXZTask(center.getX(),center.getZ());
        }
        if (!descended && c.player.getY() >= c.world.getSeaLevel() - 3
                && Math.hypot(c.player.getX()-center.getX(),c.player.getZ()-center.getZ()) > 80) {
            stowEye(c);
            return new GetToXZTask(center.getX(),center.getZ());
        }
        boolean roomLoaded = portalChunksLoaded(c, center);
        if (center.isWithinDistance(c.player.getPos(), 16)) {
            if (!roomLoaded) return null;
            if (!c.world.getBlockState(center).isOf(Blocks.END_PORTAL) && !ring(c, center)) {
                BlockPos nearby = openNear(c, center);
                if (nearby == null) {
                    center=null;descended=false;tunnelStep=null;closestApproach=Double.POSITIVE_INFINITY;lowestDescent=Double.POSITIVE_INFINITY;
                    return null;
                }
                center = nearby;
            }
        }
        if (!descended && c.player.getY() > center.getY() + 20) {
            stowEye(c);
            descending = true;
            if (c.player.isTouchingWater() && c.player.getY() >= c.world.getSeaLevel() - 3) {
                dryApproach = nearbyShore(c);
            }
            if (dryApproach != null && !dryApproach.equals(c.player.getBlockPos())) {
                setDebugState("Reach dry ground before descending to the portal");
                return new FountainCover.StandAt(dryApproach);
            }
            dryApproach = null;
            setDebugState("Descend toward the recorded portal depth");
            return new GetToYTask(center.getY() + 12);
        }
        if(c.player.squaredDistanceTo(Vec3d.ofCenter(center))>100) {
            stowEye(c);
            double remaining = c.player.getPos().distanceTo(Vec3d.ofCenter(center));
            if (remaining + 4 < closestApproach) {
                closestApproach = remaining;
                lastApproachProgress = ticks;
            }
            if (c.player.getY() < c.world.getSeaLevel() - 16
                    && (tunnelStep != null || ticks - lastApproachProgress >= 1200)) {
                Task tunnel = tunnelTowardPortal(c);
                if (tunnel != null) {setDebugState("Open a short passage toward the portal room");return tunnel;}
                lastApproachProgress = ticks;
            }
            setDebugState("Dig a path into the discovered portal room");
            BlockPos frame = center.north(2);
            BlockPos approach = roomLoaded && c.world.getBlockState(frame).isOf(Blocks.END_PORTAL_FRAME)
                    ? stand(c, frame) : center.north(3);
            return new FountainCover.StandAt(approach);
        }
        if(!spawnerChecked && c.player.getInventory().main.stream().anyMatch(s->s.getItem() instanceof net.minecraft.item.PickaxeItem)) {
            for(var p:BlockPos.iterate(center.add(-7,-3,-7),center.add(7,4,7))) {
                if(c.world.getBlockState(p).isOf(Blocks.SPAWNER)) {
                    stowEye(c);setDebugState("Clear the spawner beside the portal camp");return RangedSupplies.breakBlock(p.toImmutable());
                }
            }
            spawnerChecked=true;
        }
        if(bedReady && spawnBed!=null && !spawnBed.isFinished()) bedReady=false;
        if(!bedReady && (spawnBed!=null || c.player.getInventory().main.stream().anyMatch(s->s.getItem() instanceof BedItem))) {
            if(spawnBed==null) spawnBed=new PortalBed(center,respawn);
            if(!spawnBed.isFinished()) {
                stowEye(c);
                setDebugState("Set a survival respawn point near the portal");return spawnBed;
            }
            bedReady=true;
        }
        if(bedReady && !c.world.getBlockState(center).isOf(Blocks.END_PORTAL) && c.player.getInventory().count(Items.CHEST)>0 && cache==null)
            cache=new PortalCache(respawn.get(),false);
        if(cache!=null && !cache.isFinished()) return cache;
        if(c.world.getBlockState(center).isOf(Blocks.END_PORTAL)) {
            stowEye(c);
            setDebugState("Entering active end portal");return new FountainCover.StandAt(center.up());
        }
        BlockPos missing=null;
        double distance=Double.POSITIVE_INFINITY;
        int count=0;
        for(int i=-1;i<=1;i++) for(var p:new BlockPos[]{center.add(i,0,-2),center.add(i,0,2),center.add(-2,0,i),center.add(2,0,i)}) {
            if(c.world.getBlockState(p).get(EndPortalFrameBlock.EYE)) continue;
            count++;double d=c.player.getEyePos().squaredDistanceTo(Vec3d.ofCenter(p));
            if(d<distance) {missing=p;distance=d;}
        }
        if(c.player.getInventory().count(Items.ENDER_EYE)<count) {
            restock=true;setDebugState("Missing eyes for the remaining frames");return null;
        }
        if(missing==null || ticks<interactAfter || c.currentScreen!=null) return null;
        if(distance<19.5) {
            var eye=c.player.getEyePos();
            var delta=Vec3d.ofCenter(missing).subtract(eye);
            var hit=c.world.raycast(new RaycastContext(eye,Vec3d.ofCenter(missing),RaycastContext.ShapeType.OUTLINE,
                    RaycastContext.FluidHandling.NONE,c.player));
            if(hit.getType()==HitResult.Type.BLOCK && hit.getBlockPos().equals(missing)) {
                if(!equipEye(c)) return null;
                c.player.setYaw((float)Math.toDegrees(-Math.atan2(delta.x,delta.z)));
                c.player.setPitch((float)Math.toDegrees(-Math.atan2(delta.y,Math.hypot(delta.x,delta.z))));
                c.interactionManager.interactBlock(c.player,Hand.MAIN_HAND,hit);
                interactAfter=ticks+4;return null;
            }
        }
        stowEye(c);setDebugState("Approach an empty frame");return new FountainCover.StandAt(stand(c,missing));
    }
    private static boolean portalChunksLoaded(MinecraftClient c, BlockPos center) {
        return c.world.isChunkLoaded(center.add(-2, 0, -2)) && c.world.isChunkLoaded(center.add(-2, 0, 2))
                && c.world.isChunkLoaded(center.add(2, 0, -2)) && c.world.isChunkLoaded(center.add(2, 0, 2));
    }
    private Task tunnelTowardPortal(MinecraftClient c) {
        BlockPos feet = c.player.getBlockPos();
        if (tunnelStep != null && WaypointPursuit.choose(feet.equals(tunnelStep),
                tunnelStep.isWithinDistance(c.player.getPos(), 3.5), false) != WaypointPursuit.PURSUE) tunnelStep = null;
        if (tunnelStep == null) {
            double nearest = Math.hypot(feet.getX() - center.getX(), feet.getZ() - center.getZ());
            for (Direction direction : Direction.Type.HORIZONTAL) {
                BlockPos step = feet.offset(direction);
                double remaining = Math.hypot(step.getX() - center.getX(), step.getZ() - center.getZ());
                if (remaining >= nearest) continue;
                BlockPos lower = step.down();
                if (feet.getY() > center.getY() + 3 && clearableStep(c, lower, true)) step = lower;
                else if (!clearableStep(c, step, false)) continue;
                tunnelStep = step;
                nearest = remaining;
            }
        }
        if (tunnelStep == null) return null;
        boolean down = tunnelStep.getY() < feet.getY();
        if (!clearableStep(c, tunnelStep, down)) {tunnelStep=null;return null;}
        if (c.player.getInventory().main.stream().noneMatch(stack -> stack.getItem() instanceof net.minecraft.item.PickaxeItem))
            return RangedSupplies.collect("stone_pickaxe", 1);
        if (c.player.getInventory().main.stream().noneMatch(stack -> stack.getItem() instanceof net.minecraft.item.SwordItem)
                && c.player.getInventory().count(Items.COBBLESTONE) >= 2
                && c.player.getInventory().count(Items.STICK) > 0) return RangedSupplies.collect("stone_sword", 1);
        for (int height = down ? 2 : 1; height >= 0; height--) {
            BlockPos block = tunnelStep.up(height);
            BlockState state = c.world.getBlockState(block);
            if (state.getCollisionShape(c.world, block).isEmpty()) continue;
            if (state.isIn(BlockTags.PICKAXE_MINEABLE) && !equipMiningTool(c, state)) return null;
            return RangedSupplies.breakBlock(block);
        }
        return new FountainCover.StandAt(tunnelStep);
    }
    private static boolean equipMiningTool(MinecraftClient c, BlockState state) {
        var inventory = c.player.getInventory();
        var held = c.player.getMainHandStack();
        float speed = held.getItem() instanceof PickaxeItem ? held.getMiningSpeedMultiplier(state) : 0;
        net.minecraft.screen.slot.Slot best = null;
        for (var slot : c.player.playerScreenHandler.slots) {
            var stack = slot.getStack();
            if (slot.inventory != inventory || slot.getIndex() >= 36 || !(stack.getItem() instanceof PickaxeItem)) continue;
            float candidate = stack.getMiningSpeedMultiplier(state);
            if (candidate > speed) {best = slot; speed = candidate;}
        }
        if (best == null) return held.getItem() instanceof PickaxeItem;
        if (best.getIndex() < 9) inventory.selectedSlot = best.getIndex();
        else c.interactionManager.clickSlot(0, best.id, inventory.selectedSlot, SlotActionType.SWAP, c.player);
        return false;
    }
    private static boolean clearableStep(MinecraftClient c, BlockPos step, boolean down) {
        if (!c.world.isChunkLoaded(step) || !c.world.getBlockState(step.down()).isSideSolidFullSquare(c.world, step.down(), Direction.UP)) return false;
        for (int height = 0; height <= (down ? 2 : 1); height++) {
            BlockPos block = step.up(height);
            if (c.world.getBlockState(block).getHardness(c.world, block) < 0) return false;
            for (Direction side : Direction.values()) if (!c.world.getFluidState(block.offset(side)).isEmpty()) return false;
            if (!c.world.getFluidState(block).isEmpty()) return false;
        }
        return true;
    }
    private BlockPos nearbyShore(MinecraftClient c) {
        BlockPos closest = null;
        double score = Double.POSITIVE_INFINITY;
        for (int radius : new int[]{12, 24, 40, 64, 96, 128, 160}) {
            for (int angle = 0; angle < 16; angle++) {
                double bearing = angle * Math.PI / 8;
                int x = center.getX() + (int)Math.round(radius * Math.cos(bearing));
                int z = center.getZ() + (int)Math.round(radius * Math.sin(bearing));
                if (!c.world.isChunkLoaded(x >> 4, z >> 4)) continue;
                int y = c.world.getTopY(Heightmap.Type.MOTION_BLOCKING_NO_LEAVES, x, z);
                var candidate = new BlockPos(x, y, z);
                if (y < c.world.getSeaLevel() || !EndWaypoints.standingSpace(c, candidate)) continue;
                double distance = c.player.squaredDistanceTo(Vec3d.ofBottomCenter(candidate));
                if (distance < score) {closest = candidate; score = distance;}
            }
        }
        return closest;
    }
    private BlockPos scanChunk(MinecraftClient c) {
        int[] offset=CHUNKS[scan++%CHUNKS.length];
        int x=c.player.getChunkPos().x+offset[0],z=c.player.getChunkPos().z+offset[1];
        var chunk=c.world.getChunkManager().getChunk(x,z,ChunkStatus.FULL,false);
        if(chunk==null) return null;
        var sections=chunk.getSectionArray();
        for(int s=0;s<sections.length;s++) {
            var section=sections[s];
            if(!section.hasAny(b->b.isOf(Blocks.END_PORTAL_FRAME))) continue;
            for(int dy=0;dy<16;dy++) for(int dx=0;dx<16;dx++) for(int dz=0;dz<16;dz++) {
                var state=section.getBlockState(dx,dy,dz);
                if(!state.isOf(Blocks.END_PORTAL_FRAME)) continue;
                var frame=new BlockPos(x*16+dx,c.world.sectionIndexToCoord(s)*16+dy,z*16+dz);
                var inward=state.get(EndPortalFrameBlock.FACING);
                for(int side=-1;side<=1;side++) {
                    var candidate=frame.offset(inward,2).offset(inward.rotateYClockwise(),side);
                    if(ring(c,candidate)) return candidate;
                }
            }
        }
        return null;
    }
    private static final int[][] CHUNKS=java.util.stream.IntStream.range(0,169)
            .mapToObj(i->new int[]{i%13-6,i/13-6})
            .sorted(java.util.Comparator.comparingInt(o->o[0]*o[0]+o[1]*o[1])).toArray(int[][]::new);
    private static boolean ring(MinecraftClient c,BlockPos p) {
        for(int i=-1;i<=1;i++) for(var frame:new BlockPos[]{p.add(i,0,-2),p.add(i,0,2),p.add(-2,0,i),p.add(2,0,i)})
            if(!c.world.isChunkLoaded(frame) || !c.world.getBlockState(frame).isOf(Blocks.END_PORTAL_FRAME)) return false;
        return true;
    }
    static BlockPos openNearSpawn(MinecraftClient c) {
        return openNear(c,c.player.getBlockPos());
    }
    static BlockPos openNear(MinecraftClient c,BlockPos here) {
        for(var p:BlockPos.iterate(here.add(-12,-5,-12),here.add(12,5,12)))
            if(c.world.isChunkLoaded(p) && c.world.getBlockState(p).isOf(Blocks.END_PORTAL) && ring(c,p)) return p.toImmutable();
        return null;
    }
    private static BlockPos stand(MinecraftClient c,BlockPos frame) {
        var facing=c.world.getBlockState(frame).get(EndPortalFrameBlock.FACING).getOpposite();
        var outside=frame.offset(facing);
        for(int dy:new int[]{0,1,-1,2}) for(int side:new int[]{0,1,-1}) {
            var p=outside.offset(facing.rotateYClockwise(),side).up(dy);
            if(c.world.getFluidState(p).isEmpty() && c.world.getBlockState(p).getCollisionShape(c.world,p).isEmpty()
                    && c.world.getBlockState(p.up()).getCollisionShape(c.world,p.up()).isEmpty()
                    && !c.world.getBlockState(p.down()).getCollisionShape(c.world,p.down()).isEmpty()) return p;
        }
        return outside;
    }
    private static boolean equipEye(MinecraftClient c) {
        if(c.player.getMainHandStack().isOf(Items.ENDER_EYE)) return true;
        var inv=c.player.getInventory();
        for(var s:c.player.playerScreenHandler.slots) if(s.inventory==inv && s.getStack().isOf(Items.ENDER_EYE)) {
            if(s.getIndex()<9) inv.selectedSlot=s.getIndex();
            else c.interactionManager.clickSlot(0,s.id,inv.selectedSlot,SlotActionType.SWAP,c.player);
            break;
        }
        return false;
    }
    private static void stowEye(MinecraftClient c) {
        if(!c.player.getMainHandStack().isOf(Items.ENDER_EYE)) return;
        var inv=c.player.getInventory();
        for(var slot:c.player.playerScreenHandler.slots) {
            if(slot.inventory!=inv || !(slot.getStack().getItem() instanceof net.minecraft.item.SwordItem ||
                    slot.getStack().getItem() instanceof net.minecraft.item.PickaxeItem)) continue;
            if(slot.getIndex()<9) inv.selectedSlot=slot.getIndex();
            else c.interactionManager.clickSlot(0,slot.id,inv.selectedSlot,SlotActionType.SWAP,c.player);
            return;
        }
    }
}
