package org.ainative.minecraft;

import com.google.gson.JsonObject;
import org.ainative.minecraft.mixin.VanillaInput;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Set;
import net.minecraft.client.MinecraftClient;
import net.minecraft.client.gui.screen.CreditsScreen;
import net.minecraft.client.gui.screen.ingame.HandledScreen;
import net.minecraft.client.gui.screen.ingame.InventoryScreen;
import net.minecraft.client.option.KeyBinding;
import net.minecraft.screen.slot.SlotActionType;
import net.minecraft.util.Hand;
import net.minecraft.util.hit.BlockHitResult;
import net.minecraft.util.hit.EntityHitResult;
import net.minecraft.util.hit.HitResult;
import net.minecraft.util.math.BlockPos;

/** Uses the current player's vanilla input and interaction manager on the client thread. */
final class ActionInput {
    final String op;
    final JsonObject args;
    int remaining;
    private final List<KeyBinding> owned = new ArrayList<>();
    private BlockPos mining;
    private net.minecraft.block.BlockState original;
    private boolean using;
    private MinecraftClient client;

    ActionInput(String op, JsonObject args) {
        this.op = op;
        this.args = args;
        switch (op) {
            case "move" -> fields(args,"keys","ticks");
            case "look" -> fields(args,"yaw","pitch");
            case "select" -> fields(args,"slot");
            case "attack","interact" -> fields(args,"target_ref");
            case "mine","use" -> fields(args,"target_ref","ticks");
            case "click" -> fields(args,"screen_ref","sync_id","slot","button","mode");
            case "inventory","close_screen","respawn","progress" -> fields(args);
            default -> throw new IllegalArgumentException("unknown_op");
        }
        if (Set.of("move","use","mine").contains(op)) remaining=(int)ActionControl.integer(args,"ticks",1,200);
    }

    static void fields(JsonObject data,String... allowed) {
        if (!Set.of(allowed).containsAll(data.keySet())) throw new IllegalArgumentException("unknown_field");
    }

    void validate(MinecraftClient c,long targetRef) {
        if (Set.of("attack","interact","use","mine").contains(op) &&
                ActionControl.integer(args,"target_ref",1,Long.MAX_VALUE)!=targetRef) throw new IllegalArgumentException("stale_target");
        boolean closingCredits=op.equals("close_screen") && c.currentScreen instanceof CreditsScreen;
        if (!c.player.isAlive() && !op.equals("respawn") && !op.equals("progress") && !closingCredits)
            throw new IllegalArgumentException("player_dead");
        if (c.currentScreen!=null && !Set.of("click","close_screen","respawn","progress").contains(op))
            throw new IllegalArgumentException("screen_open");
        if (!op.equals("progress") && c.interactionManager.getCurrentGameMode()!=net.minecraft.world.GameMode.SURVIVAL)
            throw new IllegalArgumentException("survival_required");
    }

    void start(MinecraftClient c,long targetRef) {
        validate(c,targetRef);
        client=c;
        var manager=c.interactionManager;
        var hit=c.crosshairTarget;
        switch (op) {
            case "move" -> {
                if (!args.has("keys") || !args.get("keys").isJsonArray()) throw new IllegalArgumentException("invalid_keys");
                var keys=new HashSet<KeyBinding>();
                for (var el:args.getAsJsonArray("keys")) {
                    if (!el.isJsonPrimitive() || !el.getAsJsonPrimitive().isString()) throw new IllegalArgumentException("invalid_keys");
                    KeyBinding key=switch(el.getAsString()) {
                        case "forward" -> c.options.forwardKey;
                        case "back" -> c.options.backKey;
                        case "left" -> c.options.leftKey;
                        case "right" -> c.options.rightKey;
                        case "jump" -> c.options.jumpKey;
                        case "sprint" -> c.options.sprintKey;
                        case "sneak" -> c.options.sneakKey;
                        default -> throw new IllegalArgumentException("invalid_keys");
                    };
                    keys.add(key);
                }
                if(keys.isEmpty() || (keys.contains(c.options.forwardKey) && keys.contains(c.options.backKey)) ||
                        (keys.contains(c.options.leftKey) && keys.contains(c.options.rightKey))) throw new IllegalArgumentException("invalid_keys");
                if(keys.stream().anyMatch(KeyBinding::isPressed)) throw new IllegalArgumentException("input_busy");
                for(var key:keys) press(key);
            }
            case "look" -> {
                float yaw=(float)ActionControl.number(args,"yaw",-180,180);
                float pitch=(float)ActionControl.number(args,"pitch",-90,90);
                c.player.setYaw(yaw);
                c.player.setPitch(pitch);
                c.gameRenderer.updateTargetedEntity(1);
            }
            case "select" -> c.player.getInventory().selectedSlot=(int)ActionControl.integer(args,"slot",0,8);
            case "attack" -> {
                if (!(hit instanceof EntityHitResult entity)) throw new IllegalArgumentException("entity_required");
                manager.attackEntity(c.player,entity.getEntity());
                c.player.swingHand(Hand.MAIN_HAND);
            }
            case "mine" -> {
                if (!(hit instanceof BlockHitResult block) || hit.getType()!=HitResult.Type.BLOCK) throw new IllegalArgumentException("block_required");
                if(manager.isBreakingBlock() || c.options.attackKey.isPressed()) throw new IllegalArgumentException("input_busy");
                original=c.world.getBlockState(block.getBlockPos());
                if(!manager.attackBlock(block.getBlockPos(),block.getSide())) throw new IllegalArgumentException("mining_refused");
                mining=block.getBlockPos().toImmutable();
                press(c.options.attackKey);
                c.player.swingHand(Hand.MAIN_HAND);
            }
            case "use","interact" -> {
                if(c.player.isUsingItem() || c.options.useKey.isPressed()) throw new IllegalArgumentException("input_busy");
                // Use the vanilla right-click entry, including offhand fallback, containers, food and bows.
                ((VanillaInput)(Object)c).nativeObservationUse();
                if(op.equals("use") && c.player.isUsingItem()) { press(c.options.useKey); using=true; }
                else remaining=0;
            }
            case "inventory" -> c.setScreen(new InventoryScreen(c.player));
            case "close_screen" -> {
                if(c.currentScreen instanceof CreditsScreen credits) credits.close();
                else if(c.currentScreen instanceof HandledScreen<?>) c.player.closeHandledScreen();
                else throw new IllegalArgumentException("no_handled_screen");
            }
            case "click" -> {
                if(!(c.currentScreen instanceof HandledScreen<?> screen)) throw new IllegalArgumentException("no_handled_screen");
                var handler=screen.getScreenHandler();
                if(handler!=c.player.currentScreenHandler || handler.syncId!=ActionControl.integer(args,"sync_id",0,Integer.MAX_VALUE))
                    throw new IllegalArgumentException("stale_screen");
                int slot=(int)ActionControl.integer(args,"slot",0,handler.slots.size()-1);
                SlotActionType mode=switch(ActionControl.string(args,"mode")) {
                    case "pickup" -> SlotActionType.PICKUP;
                    case "quick_move" -> SlotActionType.QUICK_MOVE;
                    case "swap" -> SlotActionType.SWAP;
                    case "throw" -> SlotActionType.THROW;
                    default -> throw new IllegalArgumentException("invalid_mode");
                };
                int button=(int)ActionControl.integer(args,"button",0,mode==SlotActionType.SWAP?40:1);
                if(mode==SlotActionType.SWAP && button>8 && button!=40) throw new IllegalArgumentException("invalid_button");
                manager.clickSlot(handler.syncId,slot,button,mode,c.player);
            }
            case "respawn" -> {
                if(c.player.isAlive()) throw new IllegalArgumentException("player_alive");
                c.player.requestRespawn();
            }
            default -> throw new IllegalArgumentException("invalid_dispatch");
        }
    }

    private void press(KeyBinding key) { owned.add(key); key.setPressed(true); }

    void advance(MinecraftClient c) {
        if (--remaining<=0) return;
        if(c.currentScreen!=null || !c.player.isAlive()) throw new IllegalArgumentException("input_interrupted");
        if(mining!=null) {
            if(!c.world.getBlockState(mining).equals(original)) { remaining=0; return; }
            if(!(c.crosshairTarget instanceof BlockHitResult block) || block.getType()!=HitResult.Type.BLOCK ||
                    !mining.equals(block.getBlockPos())) throw new IllegalArgumentException("target_changed");
            // Vanilla advances mining from the held attack key once per tick.
        }
        if(using && !c.player.isUsingItem()) remaining=0;
    }

    void release() {
        for(var key:owned) key.setPressed(false);
        owned.clear();
        if(client!=null && client.player!=null && client.interactionManager!=null) {
            if(mining!=null && client.interactionManager.isBreakingBlock()) client.interactionManager.cancelBlockBreaking();
            if(using && client.player.isUsingItem()) client.interactionManager.stopUsingItem(client.player);
        }
        using=false;
        mining=null;
    }
}
