package org.ainative.minecraft;

import com.google.gson.JsonObject;
import net.minecraft.client.MinecraftClient;
import net.minecraft.entity.LivingEntity;
import net.minecraft.entity.boss.dragon.EnderDragonPart;
import net.minecraft.item.Item;
import net.minecraft.registry.Registries;
import net.minecraft.server.network.ServerPlayerEntity;
import net.minecraft.util.Identifier;
import net.minecraft.util.hit.BlockHitResult;
import net.minecraft.util.hit.EntityHitResult;
import net.minecraft.util.hit.HitResult;
import net.minecraft.util.math.BlockPos;
import net.minecraft.util.math.Box;

/** Only immutable measurements cross the integrated server/client thread boundary. */
final class ServerEffect {
    record Point(double x,double y,double z) {
        double distance(Point other) { return Math.hypot(Math.hypot(x-other.x,y-other.y),z-other.z); }
    }
    record Sample(long server_tick,String dim,Object value) {}
    final long binding;
    final String kind;
    private double threshold;
    private Item item;
    private BlockPos pos;
    private int entity;
    volatile boolean dispatched;
    volatile Sample before;
    volatile Sample after;

    ServerEffect(MinecraftClient c,long binding,JsonObject expect,boolean query) {
        this.binding=binding;
        kind=query?"progress":ActionControl.string(expect,"kind");
        switch(kind) {
            case "progress" -> { if(!query) throw new IllegalArgumentException("invalid_expect"); }
            case "inventory_delta" -> {
                ActionInput.fields(expect,"kind","item","delta");
                var id=Identifier.tryParse(ActionControl.string(expect,"item"));
                if(id==null || !Registries.ITEM.containsId(id)) throw new IllegalArgumentException("unknown_item");
                item=Registries.ITEM.get(id);
                threshold=ActionControl.integer(expect,"delta",-4096,4096);
                if(threshold==0) throw new IllegalArgumentException("zero_delta");
            }
            case "moved" -> {
                ActionInput.fields(expect,"kind","distance");
                threshold=ActionControl.number(expect,"distance",0.01,64);
            }
            case "selected" -> {
                ActionInput.fields(expect,"kind","slot");
                threshold=ActionControl.integer(expect,"slot",0,8);
            }
            case "block_change" -> {
                ActionInput.fields(expect,"kind","at");
                if(!(c.crosshairTarget instanceof BlockHitResult hit) || hit.getType()!=HitResult.Type.BLOCK)
                    throw new IllegalArgumentException("block_required");
                pos=switch(ActionControl.string(expect,"at")) {
                    case "hit" -> hit.getBlockPos().toImmutable();
                    case "adjacent" -> hit.getBlockPos().offset(hit.getSide()).toImmutable();
                    default -> throw new IllegalArgumentException("invalid_block_offset");
                };
            }
            case "target_damage" -> {
                ActionInput.fields(expect,"kind");
                if(!(c.crosshairTarget instanceof EntityHitResult hit)) throw new IllegalArgumentException("entity_required");
                var target=hit.getEntity() instanceof EnderDragonPart part?part.owner:hit.getEntity();
                if(!(target instanceof LivingEntity)) throw new IllegalArgumentException("living_target_required");
                entity=target.getId();
            }
            default -> throw new IllegalArgumentException("invalid_expect");
        }
    }

    void sample(ServerPlayerEntity p,long tick,GameProgress progress) {
        if(before!=null && !dispatched) return;
        Object value=switch(kind) {
            case "progress" -> progress;
            case "inventory_delta" -> p.getInventory().count(item);
            case "moved" -> new Point(p.getX(),p.getY(),p.getZ());
            case "selected" -> p.getInventory().selectedSlot;
            case "block_change" -> !p.getWorld().isChunkLoaded(pos) || new Box(pos).squaredMagnitude(p.getEyePos())>25
                    ? null : Registries.BLOCK.getId(p.getWorld().getBlockState(pos).getBlock()).toString();
            case "target_damage" -> p.getWorld().getEntityById(entity) instanceof LivingEntity living
                    ? living.getHealth() : null;
            default -> throw new IllegalStateException(kind);
        };
        if(value==null) return;
        var sample=new Sample(tick,p.getWorld().getRegistryKey().getValue().toString(),value);
        if(before==null) before=sample;
        else if(after==null || !matches(before,after)) after=sample; // Retain short-lived positive evidence.
    }

    boolean matches(Sample first,Sample last) {
        if(last==null || !first.dim().equals(last.dim()) || first.server_tick()>=last.server_tick()) return false;
        return switch(kind) {
            case "inventory_delta" -> {
                int delta=(int)last.value()-(int)first.value();
                yield threshold>0?delta>=threshold:delta<=threshold;
            }
            case "selected" -> (int)last.value()==threshold;
            case "moved" -> ((Point)last.value()).distance((Point)first.value())>=threshold;
            case "block_change" -> !last.value().equals(first.value());
            case "target_damage" -> (float)last.value()<(float)first.value();
            default -> false;
        };
    }
}
