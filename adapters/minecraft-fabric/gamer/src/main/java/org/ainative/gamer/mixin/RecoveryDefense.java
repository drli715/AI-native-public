package org.ainative.gamer.mixin;

import adris.altoclef.Settings;
import org.ainative.gamer.SurvivalChallenge;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(value = Settings.class, remap = false)
abstract class RecoveryDefense {
    @Inject(method = "shouldDealWithAnnoyingHostiles", at = @At("RETURN"), cancellable = true)
    private void protectUnequippedRecovery(CallbackInfoReturnable<Boolean> result) {
        if (SurvivalChallenge.needsRecoveryDefense()) result.setReturnValue(true);
    }
}
