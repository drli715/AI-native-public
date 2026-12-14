package org.ainative.gamer;

import adris.altoclef.tasks.resources.CollectBlockByOneTask;
import adris.altoclef.tasksystem.Task;
import net.minecraft.block.Blocks;
import net.minecraft.client.MinecraftClient;
import net.minecraft.item.Items;
import net.minecraft.util.math.BlockPos;
import net.minecraft.world.Heightmap;

/** A two-block-high end-stone roof limits upward knockback while shooting across the island. */
final class ArcheryCover extends Task {
    private final BlockPos station;
    private final BlockPos[] structure=new BlockPos[11];
    private int ticks;
    private boolean complete;
    private Task place;
    private BlockPos placing;
    private final Task materials=new CollectBlockByOneTask.CollectEndStoneTask(14);

    private ArcheryCover(BlockPos station) {
        this.station=station;
        var post=station.add(-1,0,-1);
        structure[0]=post;structure[1]=post.up();
        int i=2;
        for(int z=-1;z<=1;z++) for(int x=-1;x<=1;x++) structure[i++]=station.add(x,2,z);
    }
    static ArcheryCover find(MinecraftClient c,BlockPos area) {
        if(area==null) return null;
        for(int r=0;r<=5;r++) for(int dx=-r;dx<=r;dx++) for(int dz=-r;dz<=r;dz++) {
            if(Math.max(Math.abs(dx),Math.abs(dz))!=r) continue;
            int x=area.getX()+dx,z=area.getZ()+dz;
            int y=c.world.getTopY(Heightmap.Type.MOTION_BLOCKING,x,z);
            var p=new BlockPos(x,y,z);
            if(Math.abs(y-area.getY())>3) continue;
            boolean flat=true;
            for(var floor:BlockPos.iterate(p.add(-1,-1,-1),p.add(1,-1,1))) {
                if(!c.world.getBlockState(floor).isOf(Blocks.END_STONE) || !c.world.isAir(floor.up()) ||
                        !c.world.isAir(floor.up(2)) || !c.world.isAir(floor.up(3))) {flat=false;break;}
            }
            if(flat) return new ArcheryCover(p);
        }
        return null;
    }
    BlockPos station() {return complete?station:null;}
    @Override protected Task onTick() {
        var c=MinecraftClient.getInstance();ticks++;
        int missing=0;BlockPos next=null;
        for(var p:structure) if(!c.world.getBlockState(p).isOf(Blocks.END_STONE)) {if(next==null) next=p;missing++;}
        if(missing==0) {complete=true;return null;}
        if(c.player.getInventory().count(Items.END_STONE)<missing) return materials;
        if(!next.equals(placing)) {placing=next;place=RangedSupplies.placeEndStone(next);}
        return place;
    }
    @Override public boolean isFinished() {return complete || ticks>=1800;}
    @Override protected void onStart() {}
    @Override protected void onStop(Task next) {}
    @Override protected boolean isEqual(Task other) {return this==other;}
    @Override protected String toDebugString() {return "Build low end-stone cover for ranged combat";}
}
