package org.ainative.gamer.mixin;

import adris.altoclef.chains.FoodChain;
import org.ainative.gamer.SurvivalChallenge;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(value = FoodChain.class, remap = false)
abstract class EndFood {
    @Shadow
    private void stopEat() { throw new AssertionError(); }

    @Inject(method = "getPriority", at = @At("HEAD"), cancellable = true)
    private void letEndBattleManageMeals(CallbackInfoReturnable<Float> result) {
        if (!SurvivalChallenge.handlesEndCombat()) return;
        stopEat();
        result.setReturnValue(Float.NEGATIVE_INFINITY);
    }
}
