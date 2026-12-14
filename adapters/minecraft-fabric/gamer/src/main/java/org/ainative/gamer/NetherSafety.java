package org.ainative.gamer;

import adris.altoclef.AltoClef;
import it.unimi.dsi.fastutil.longs.LongOpenHashSet;
import java.util.function.Predicate;
import net.minecraft.client.MinecraftClient;
import net.minecraft.entity.effect.StatusEffects;
import net.minecraft.registry.tag.FluidTags;
import net.minecraft.util.math.BlockPos;
import net.minecraft.util.math.Direction;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import adris.altoclef.BotBehaviour;
import net.minecraft.world.World;
import net.minecraft.block.BedBlock;
import net.minecraft.block.enums.BedPart;

/** Publish a client-thread sample to Baritone's path workers. Never load chunks from a path worker. */
final class NetherSafety {
    private volatile LongOpenHashSet forbidden=new LongOpenHashSet();
    private volatile LongOpenHashSet lavaWalls=new LongOpenHashSet();
    private record BedGuard(BlockPos head,BlockPos foot) {
        boolean protects(BlockPos pos) {
            return pos.equals(head) || pos.equals(foot) || pos.equals(head.down()) || pos.equals(foot.down());
        }
    }
    private volatile BedGuard bed;
    private boolean enabled,parkour,parkourPlace,diagonal;
    private int ticks;

    @SuppressWarnings({"unchecked","rawtypes"})
    void open(AltoClef engine) {
        engine.getBehaviour().push();
        // Java generic erasure is shared between the named and intermediary APIs.
        Predicate hazard=p->p instanceof BlockPos pos && forbidden.contains(pos.asLong());
        try {
            engine.getBehaviour().avoidWalkingThrough(hazard);
            Predicate wall=p->p instanceof BlockPos pos && (lavaWalls.contains(pos.asLong()) || protectedBed(pos));
            // Select the predicate overload rather than the mapped BlockPos overload.
            MethodHandles.publicLookup().findVirtual(BotBehaviour.class,"avoidBlockBreaking",
                    MethodType.methodType(void.class,Predicate.class)).invokeExact(engine.getBehaviour(),wall);
            RangedSupplies.protect(engine.getBehaviour());
        } catch(Throwable e) {engine.getBehaviour().pop();throw new IllegalStateException("Cannot install survival path policy",e);}
    }
    boolean protectedBed(BlockPos p) {var guard=bed;return guard!=null && guard.protects(p);}
    void update(MinecraftClient c,AltoClef engine,BlockPos respawn) {
        if(c.world.getRegistryKey()!=World.OVERWORLD || respawn==null || !c.world.isChunkLoaded(respawn)) bed=null;
        else {
            var state=c.world.getBlockState(respawn);
            if(!(state.getBlock() instanceof BedBlock)) bed=null;
            else if(bed==null || !bed.protects(respawn)) {
                var facing=state.get(BedBlock.FACING);
                var other=respawn.offset(state.get(BedBlock.PART)==BedPart.HEAD?facing.getOpposite():facing);
                bed=new BedGuard(respawn,other);
            }
        }
        boolean needed=c.world.getRegistryKey()==World.NETHER && !c.player.hasStatusEffect(StatusEffects.FIRE_RESISTANCE);
        if(!needed) {restore(engine);return;}
        var settings=engine.getClientBaritoneSettings();
        if(!enabled) {
            enabled=true;
            parkour=settings.allowParkour.value;
            parkourPlace=settings.allowParkourPlace.value;
            diagonal=settings.allowDiagonalDescend.value;
            settings.allowParkour.value=false;
            settings.allowParkourPlace.value=false;
            settings.allowDiagonalDescend.value=false;
            ticks=0;
        }
        if(ticks++%10!=0) return;
        var avoid=new LongOpenHashSet();
        var walls=new LongOpenHashSet();
        var base=c.player.getBlockPos();
        if(!c.player.isInLava()) {
            var pos=new BlockPos.Mutable();
            for(int x=base.getX()-12;x<=base.getX()+12;x++) for(int z=base.getZ()-12;z<=base.getZ()+12;z++) {
                if(!c.world.isChunkLoaded(x>>4,z>>4)) continue;
                for(int y=base.getY()-6;y<=base.getY()+3;y++) {
                    if(!c.world.getFluidState(pos.set(x,y,z)).isIn(FluidTags.LAVA)) continue;
                    avoid.add(pos.asLong());
                    for(Direction side:Direction.values()) walls.add(BlockPos.asLong(x+side.getOffsetX(),y+side.getOffsetY(),z+side.getOffsetZ()));
                    if(c.world.getFluidState(pos.set(x,y+1,z)).isIn(FluidTags.LAVA)) continue;
                    for(int h=1;h<=6;h++) {
                        var air=pos.set(x,y+h,z);
                        if(!c.world.getBlockState(air).getCollisionShape(c.world,air).isEmpty()) break;
                        avoid.add(air.asLong());
                    }
                }
            }
            avoid.remove(base.asLong());
        }
        forbidden=avoid;
        lavaWalls=walls;
    }
    boolean nearbyLava() {return !forbidden.isEmpty();}
    private void restore(AltoClef engine) {
        if(!enabled) return;
        var settings=engine.getClientBaritoneSettings();
        settings.allowParkour.value=parkour;
        settings.allowParkourPlace.value=parkourPlace;
        settings.allowDiagonalDescend.value=diagonal;
        forbidden=new LongOpenHashSet();
        lavaWalls=new LongOpenHashSet();
        enabled=false;
    }
    void close(AltoClef engine) {
        bed=null;
        restore(engine);
        engine.getBehaviour().pop();
    }
}
