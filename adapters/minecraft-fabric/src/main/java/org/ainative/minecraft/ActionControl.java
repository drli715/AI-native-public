package org.ainative.minecraft;

import com.google.gson.JsonObject;
import com.google.gson.JsonPrimitive;
import java.nio.file.Path;
import java.util.LinkedHashMap;
import java.util.Map;
import net.minecraft.client.MinecraftClient;
import net.minecraft.server.network.ServerPlayerEntity;

final class ActionControl {
    private final ActionMailbox mailbox;
    private ActionMailbox.Request active;
    private ActionInput input;
    private volatile ServerEffect effect;
    private boolean dispatched;
    private long expiry;
    private long generation;
    private long clientTick;

    ActionControl(Path directory,String session) { mailbox=new ActionMailbox(directory,session); }

    static String string(JsonObject object,String name) {
        if(!object.has(name) || !(object.get(name) instanceof JsonPrimitive p) || !p.isString())
            throw new IllegalArgumentException("invalid_"+name);
        return p.getAsString();
    }
    static long integer(JsonObject object,String name,long min,long max) {
        if(!object.has(name) || !(object.get(name) instanceof JsonPrimitive p) || !p.isNumber())
            throw new IllegalArgumentException("invalid_"+name);
        long value;
        try { value=p.getAsBigDecimal().longValueExact(); }
        catch(ArithmeticException | NumberFormatException invalid) { throw new IllegalArgumentException("invalid_"+name); }
        if(value<min || value>max) throw new IllegalArgumentException("invalid_"+name);
        return value;
    }
    static double number(JsonObject object,String name,double min,double max) {
        if(!object.has(name) || !(object.get(name) instanceof JsonPrimitive p) || !p.isNumber())
            throw new IllegalArgumentException("invalid_"+name);
        double n=p.getAsDouble();
        if(!Double.isFinite(n) || n<min || n>max) throw new IllegalArgumentException("invalid_"+name);
        return n;
    }
    private static JsonObject object(JsonObject data,String key) {
        if(!data.has(key)) return new JsonObject();
        if(!data.get(key).isJsonObject()) throw new IllegalArgumentException("invalid_"+key);
        return data.getAsJsonObject(key);
    }

    void sampleServer(ServerPlayerEntity player,long binding,long tick,GameProgress progress) {
        var snapshot=effect;
        if(snapshot!=null && snapshot.binding==binding) snapshot.sample(player,tick,progress);
    }

    void tick(MinecraftClient c,long binding,long tick,long targetRef,long screenRef) {
        clientTick=tick;
        var next=mailbox.current;
        if(next==null || next.result.isDone()) return;
        try {
            if(active==null) {
                active=next;
                var data=next.data;
                ActionInput.fields(data,"v","seq","session","binding","expires_ms","op","args","expect");
                generation=integer(data,"binding",1,Long.MAX_VALUE);
                expiry=integer(data,"expires_ms",1,Long.MAX_VALUE);
                if(expiry-System.currentTimeMillis()>30_000) throw new IllegalArgumentException("deadline_too_far");
                input=new ActionInput(string(data,"op"),object(data,"args"));
                input.validate(c,targetRef);
                if(input.op.equals("progress") && data.has("expect")) throw new IllegalArgumentException("invalid_expect");
                if(data.has("expect") || input.op.equals("progress")) effect=new ServerEffect(c,binding,object(data,"expect"),input.op.equals("progress"));
            }
            if(binding!=generation) { interrupt("stale_binding"); return; }
            if(next.cancel) { interrupt("cancelled"); return; }
            if(System.currentTimeMillis()>=expiry) { interrupt("deadline"); return; }
            if(!dispatched) {
                if(effect!=null && effect.before==null) return;
                if(input.op.equals("progress")) {
                    finish("observed","server_snapshot",effect.before); return;
                }
                if(input.op.equals("click") && integer(input.args,"screen_ref",1,Long.MAX_VALUE)!=screenRef)
                    throw new IllegalArgumentException("stale_screen");
                input.start(c,targetRef);
                dispatched=true;
                if(effect!=null) effect.dispatched=true;
            } else if(input.remaining>0) {
                input.advance(c);
            }
            if(input.remaining>0) return;
            input.release();
            if(effect==null) finish("applied","client_input",null);
            else if(effect.matches(effect.before,effect.after)) finish("confirmed","server_condition",evidence());
        } catch(IllegalArgumentException invalid) {
            interrupt(invalid.getMessage());
        } catch(RuntimeException unexpected) {
            org.slf4j.LoggerFactory.getLogger("native_observation").error("Action processing failed",unexpected);
            finish("unknown","runtime_error",evidence());
        }
    }

    private Object evidence() {
        if(effect==null) return null;
        var values=new LinkedHashMap<String,Object>();
        values.put("kind",effect.kind);
        if(effect.before!=null) values.put("before",effect.before);
        if(effect.after!=null) values.put("after",effect.after);
        return Map.copyOf(values);
    }
    void interrupt(String reason) {
        if(active!=null) finish(dispatched?"unconfirmed":"rejected",reason,evidence());
    }
    private void finish(String status,String reason,Object evidence) {
        if(input!=null) input.release();
        active.result.complete(new ActionMailbox.Result(status,reason,dispatched,clientTick,evidence));
        active=null;
        input=null;
        effect=null;
        dispatched=false;
    }
    void close() {
        interrupt("session_closed");
        mailbox.close();
    }
}
