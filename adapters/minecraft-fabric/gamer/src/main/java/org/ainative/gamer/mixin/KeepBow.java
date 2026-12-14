package org.ainative.gamer.mixin;

import adris.altoclef.tasks.speedrun.beatgame.BeatMinecraftTask;
import java.util.Arrays;
import net.minecraft.item.Item;
import net.minecraft.item.Items;
import org.ainative.gamer.SurvivalChallenge;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.ModifyVariable;

@Mixin(value=BeatMinecraftTask.class,remap=false)
abstract class KeepBow {
    @ModifyVariable(method="throwAwayItems",at=@At("HEAD"),argsOnly=true,ordinal=0)
    private static Item[] keepExpeditionSupplies(Item[] items) {
        if(!SurvivalChallenge.ownsInputs()) return items;
        return Arrays.stream(items).filter(i->i!=Items.BOW && i!=Items.ARROW && i!=Items.SPECTRAL_ARROW && i!=Items.TIPPED_ARROW && i!=Items.GOLD_INGOT &&
                i!=Items.CARVED_PUMPKIN && i!=Items.CHEST &&
                i!=Items.POTION && i!=Items.SPLASH_POTION && i!=Items.FEATHER && i!=Items.STRING).toArray(Item[]::new);
    }
}
