package org.ainative.gamer;

import net.minecraft.nbt.NbtCompound;
import net.minecraft.util.math.BlockPos;
import net.minecraft.world.PersistentState;
import java.util.Objects;

/** Stored by the integrated server alongside this world's other persistent state. */
final class RecoveryMemory extends PersistentState {
    BlockPos death,portal,chest;
    boolean refit;

    static RecoveryMemory read(NbtCompound nbt) {
        var memory=new RecoveryMemory();
        if(nbt.contains("death")) memory.death=BlockPos.fromLong(nbt.getLong("death"));
        if(nbt.contains("portal")) memory.portal=BlockPos.fromLong(nbt.getLong("portal"));
        if(nbt.contains("chest")) memory.chest=BlockPos.fromLong(nbt.getLong("chest"));
        memory.refit=nbt.getBoolean("refit");
        return memory;
    }
    void update(BlockPos newDeath,BlockPos knownPortal,BlockPos knownChest,boolean needsRefit) {
        if(Objects.equals(death,newDeath) && Objects.equals(portal,knownPortal) && Objects.equals(chest,knownChest) && refit==needsRefit) return;
        death=newDeath;portal=knownPortal;chest=knownChest;refit=needsRefit;markDirty();
    }
    @Override public NbtCompound writeNbt(NbtCompound nbt) {
        if(death!=null) nbt.putLong("death",death.asLong());
        if(portal!=null) nbt.putLong("portal",portal.asLong());
        if(chest!=null) nbt.putLong("chest",chest.asLong());
        nbt.putBoolean("refit",refit);return nbt;
    }
}
