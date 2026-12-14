package org.ainative.gamer.mixin;

import net.minecraft.client.MinecraftClient;
import net.minecraft.client.world.ClientWorld;
import org.ainative.gamer.SurvivalChallenge;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

/** Task cleanup can use the inventory controller, so run before Vanilla disconnects the play channel. */
@Mixin(ClientWorld.class)
abstract class LeaveWorld {
    @Inject(method="disconnect",at=@At("HEAD"))
    private void releaseControl(CallbackInfo ci) {
        SurvivalChallenge.releaseWorld(MinecraftClient.getInstance());
    }
}
