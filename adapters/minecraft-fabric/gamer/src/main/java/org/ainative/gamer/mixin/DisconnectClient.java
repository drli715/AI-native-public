package org.ainative.gamer.mixin;

import net.minecraft.client.MinecraftClient;
import net.minecraft.client.gui.screen.Screen;
import org.ainative.gamer.SurvivalChallenge;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(MinecraftClient.class)
abstract class DisconnectClient {
    @Inject(method="disconnect(Lnet/minecraft/client/gui/screen/Screen;)V",at=@At("HEAD"))
    private void releaseControl(Screen screen,CallbackInfo ci) {
        SurvivalChallenge.releaseWorld((MinecraftClient)(Object)this);
    }
}
