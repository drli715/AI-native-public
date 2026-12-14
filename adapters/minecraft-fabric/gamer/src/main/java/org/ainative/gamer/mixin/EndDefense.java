package org.ainative.gamer.mixin;

import adris.altoclef.chains.MobDefenseChain;
import adris.altoclef.tasks.movement.DodgeProjectilesTask;
import adris.altoclef.tasks.movement.RunAwayFromHostilesTask;
import org.ainative.gamer.SurvivalChallenge;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(value=MobDefenseChain.class,remap=false)
abstract class EndDefense {
    @Inject(method="getPriority",at=@At("RETURN"),cancellable=true)
    private void resumeCombatWhenSafe(CallbackInfoReturnable<Float> result) {
        float priority=result.getReturnValue();
        if (priority < 50 || priority > 80) return;
        var task=((MobDefenseChain)(Object)this).getCurrentTask();
        // Generic flight can keep selecting distant goals at low health. EndBattle manages the local retreat and meals.
        if ((task instanceof DodgeProjectilesTask || task instanceof RunAwayFromHostilesTask)
                && SurvivalChallenge.handlesEndCombat()) {
            result.setReturnValue(0f);
        } else if ((task == null || task instanceof RunAwayFromHostilesTask) && SurvivalChallenge.idleFlightCannotHeal()) {
            result.setReturnValue(0f);
        }
    }
}
