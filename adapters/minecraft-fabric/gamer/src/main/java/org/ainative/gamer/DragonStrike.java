package org.ainative.gamer;

import net.minecraft.client.MinecraftClient;
import net.minecraft.entity.boss.dragon.EnderDragonEntity;
import net.minecraft.entity.boss.dragon.EnderDragonPart;
import net.minecraft.item.SwordItem;
import net.minecraft.screen.slot.SlotActionType;
import net.minecraft.util.Hand;
import net.minecraft.util.hit.EntityHitResult;
import net.minecraft.util.math.MathHelper;
import net.minecraft.util.math.Vec3d;

/** Use a normal, raycast-verified sword hit when a dragon part passes within survival reach. */
final class DragonStrike {
    static boolean tryMelee(MinecraftClient client) {
        var player=client.player;
        if(client.currentScreen!=null || player.isUsingItem() || player.getAttackCooldownProgress(.5f)<.92f) return false;
        Vec3d eye=player.getEyePos();
        for(var entity:client.world.getEntities()) {
            if(!(entity instanceof EnderDragonEntity dragon) || !dragon.isAlive()) continue;
            for(var part:dragon.getBodyParts()) {
                var box=part.getBoundingBox();
                if(box.squaredMagnitude(eye)>8.9) continue;
                Vec3d point=new Vec3d(MathHelper.clamp(eye.x,box.minX,box.maxX),
                        MathHelper.clamp(eye.y,box.minY,box.maxY),MathHelper.clamp(eye.z,box.minZ,box.maxZ));
                Vec3d delta=point.lerp(box.getCenter(),.03).subtract(eye);
                float yaw=player.getYaw(), pitch=player.getPitch();
                player.setYaw((float)Math.toDegrees(-Math.atan2(delta.x,delta.z)));
                player.setPitch((float)Math.toDegrees(-Math.atan2(delta.y,Math.hypot(delta.x,delta.z))));
                client.gameRenderer.updateTargetedEntity(1);
                if(client.crosshairTarget instanceof EntityHitResult hit &&
                        (hit.getEntity()==dragon || hit.getEntity() instanceof EnderDragonPart limb && limb.owner==dragon)) {
                    if(equipSword(client)) {
                        client.interactionManager.attackEntity(player,hit.getEntity());
                        player.swingHand(Hand.MAIN_HAND);
                    }
                    return true;
                }
                player.setYaw(yaw); player.setPitch(pitch);
                client.gameRenderer.updateTargetedEntity(1);
            }
        }
        return false;
    }

    private static boolean equipSword(MinecraftClient c) {
        var inv=c.player.getInventory();
        if(c.player.getMainHandStack().getItem() instanceof SwordItem) return true;
        for(var slot:c.player.playerScreenHandler.slots) {
            if(slot.inventory!=inv || !(slot.getStack().getItem() instanceof SwordItem)) continue;
            if(slot.getIndex()<9) inv.selectedSlot=slot.getIndex();
            else c.interactionManager.clickSlot(c.player.playerScreenHandler.syncId,slot.id,inv.selectedSlot,SlotActionType.SWAP,c.player);
            return false; // Allow the selected slot / swap and the attack cooldown to settle.
        }
        return true; // If no sword survived, a normal unarmed hit can still carry player attribution.
    }
}
