"""Versioned V07 extension of the frozen V04 host; no edits to V04 or upstream."""


def adapt_runner(text):
    def replace(old,new):
        nonlocal text
        assert text.count(old)==1, "Frozen V04 host anchor changed: "+old[:80]
        text=text.replace(old,new,1)
    text='#[path = "visual/renderer.rs"]\nmod visual;\n'+text.replace("//!","//",1)
    replace('                |_| {},\n                evidence.join("client"),',
        '                veloren_voxygen::native_agent_local_systems,\n                evidence.join("client"),')
    replace('    settings.map_file = Some(server::FileOpts::Load(world.join("map.bin")));',
        '''    settings.map_file = Some(if std::env::var_os("VV_PREPARE_WORLD").is_some() {
        if world.join("map.bin").exists() {server::FileOpts::Load(world.join("map.bin"))}
        else {server::FileOpts::Save(world.join("map.bin"),server::GenOpts{
            x_lg:8,y_lg:8,..Default::default()
        })}
    } else { server::FileOpts::Load(world.join("map.bin")) });
    settings.day_length=30.0;''')
    replace('struct Game {\n    client: Option<Client>,',
        'struct Game {\n    graphics: Option<visual::Graphics>,\n    client: Option<Client>,')
    replace('        let mut g = Self {\n            client: Some(client),',
        '        let mut g = Self {\n            graphics:None,\n            client: Some(client),')
    replace('        g.client.as_mut().unwrap().load_character_list();',
        '''        let credential=std::env::var_os("VV_CREDENTIAL_FILE").map(PathBuf::from)
            .unwrap_or_else(||PathBuf::from(".env"));
        let visual=std::env::var("VV_PERCEPTION").is_ok_and(|s|s=="visual");
        veloren_voxygen::native_agent_render_init(g.client.as_mut().unwrap().state_mut().ecs_mut());
        g.graphics=Some(visual::Graphics::new(g.client.as_ref().unwrap(),&g._rt,
            evidence,world,visual,family!=0,&credential)?);
        g.client.as_mut().unwrap().load_character_list();''')
    replace('        let id = g\n            .client',
        '''        if std::env::var_os("VV_PREPARE_WORLD").is_some()
            && g.client.as_ref().unwrap().character_list().characters.is_empty() {
            let body=comp::body::humanoid::Body::iter()
                .find(|b|b.species==comp::body::humanoid::Species::Human).ok_or("native human body")?;
            let c=g.client.as_ref().unwrap();
            let sites=c.possible_starting_sites().iter().filter_map(|id|c.sites().get(id).map(|site|
                json!({"id":id,"label":site.marker.label,"position":[site.marker.wpos.x,site.marker.wpos.y]}))).collect::<Vec<_>>();
            fs::write(evidence.join("native-starting-sites.json"),serde_json::to_vec_pretty(&sites)?)?;
            let requested_site=std::env::var("VV_START_SITE").unwrap_or_else(|_|"Ton".into());
            let start_site=c.possible_starting_sites().iter().find(|id|
                c.sites().get(*id).is_some_and(|site|matches!(&site.marker.label,
                    Some(comp::Content::Plain(name)) if name==&requested_site))).copied().ok_or("requested native starting site is unavailable; keep this failure")?;
            g.client.as_mut().unwrap().create_character("V07 Local".into(),
                Some("common.items.weapons.sword.starter".into()),None,
                comp::Body::Humanoid(body),false,Some(start_site));
            let started=Instant::now();
            while g.client.as_ref().unwrap().character_list().loading {
                g.tick_raw(&comp::ControllerInputs::default())?;
                if started.elapsed().as_secs()>60 {return Err("native create-character timeout".into());}
            }
        }
        let id = g
            .client''')
    replace('        c.cleanup();\n        Ok(())',
        '''        if let Some(graphics)=&mut self.graphics { graphics.draw(c,self.goal)?; }
        c.cleanup();
        Ok(())''')
    replace('        g.home = g.self_snapshot().unwrap().position;',
        '''        let render_start=Instant::now();
        while !g.graphics.as_ref().unwrap().ready() {
            g.tick_raw(&comp::ControllerInputs::default())?;
            if render_start.elapsed().as_secs()>120 {return Err("actual rendered PNG readiness deadline".into());}
        }
        for _ in 0..60 {g.tick_raw(&comp::ControllerInputs::default())?;}
        g.home = g.self_snapshot().unwrap().position;''')
    replace('        g.target = r.recv_timeout(Duration::from_secs(3))?;',
        '''        g.target = r.recv_timeout(Duration::from_secs(3))?;
        g.graphics.as_mut().unwrap().arm();''')
    replace('                if visible {\n                    if let Some(health) = health {',
        '''                if visible && self.graphics.as_ref().is_some_and(|gfx|gfx.allows(self.target)) {
                    if let Some(health) = health {''')
    replace('                        v.target_health = health;',
        '''                        v.target_health = health;
                        self.graphics.as_ref().unwrap().observed_target_hint(self.target,v.target);''')
    replace('        Ok(v)\n    }\n    fn finish(',
        '''        if self.family==2 && self.graphics.as_ref().unwrap()
            .native_target_dead(c,self.target) { v.flags |= 32; }
        Ok(v)
    }
    fn finish(''')
    replace('        h.observe(&mut v, t.tick, t.sim)?;',
        '''        // The life receipt is V07 application-only. Preserve V04/Core observations.
        let native_life=v.flags&32;
        v.flags &= !32;
        h.observe(&mut v, t.tick, t.sim)?;
        v.flags |= native_life;''')
    replace('    let initial = g.view()?;',
        '''    if std::env::var_os("VV_PREPARE_WORLD").is_some() {
        for _ in 0..300 {g.step(&comp::ControllerInputs::default(),None,&mut trace)?;}
        let own=g.self_snapshot().ok_or("native prepared self missing")?;
        fs::write(evidence.join("native-prepared.json"),serde_json::to_vec_pretty(&json!({
            "world_seed":424242,"position":own.position,"health":own.health,"alive":own.alive,
            "rendered":true,"model_requests":0,"normal_native_save_required":true
        }))?)?;
        g.finish(&mut trace)?;
        let mut worlds=veloren_voxygen::singleplayer::SingleplayerWorlds::load(&evidence.join("metadata-writer"));
        worlds.worlds.push(veloren_voxygen::singleplayer::SingleplayerWorld{
            name:"V07 Ton native baseline".into(),gen_opts:Some(server::GenOpts{x_lg:8,y_lg:8,..Default::default()}),
            day_length:30.0,seed:424242,is_generated:true,path:world_path.to_path_buf(),map_path:world_path.join("map.bin")
        });
        worlds.current=Some(worlds.worlds.len()-1);
        worlds.save_current_meta();
        if !world_path.join("meta.ron").is_file() {return Err("native metadata writer failed".into());}
        fs::write(evidence.join("native-save-complete.json"),b"{\\"normal_save\\":true}")?;
        return Ok(());
    }
    let initial = g.view()?;''')
    replace('        if c.finish_proposal == 1 {',
        '''        // Public-goal/self/authorized-memory movement never needs a new image.
        // Fresh image admission is still enforced for every pickup/attack and aim.
        // Pace only an actual neutral proposal so missing images cannot spin away
        // all128 actions; keep native release/core processing available throughout.
        if c.kind==0 && c.finish_proposal==0 {
            let pause=Instant::now();
            while pause.elapsed()<Duration::from_secs(1)
                && g.graphics.as_ref().unwrap().needs_freshness_wait()
                && case_start.elapsed().as_secs_f64()<120.0 {
                g.step(&comp::ControllerInputs::default(),Some(&mut h),&mut trace)?;
                trace.add(json!({"type":"perception_wait","world":world,
                    "reason":"neutral proposal without fresh scene","local_neutral":true}))?;
            }
        }
        if c.finish_proposal == 1 {''')
    replace('    g.finish(&mut trace)?;\n    let summary = json!',
        '''    if let Some(gfx)=&mut g.graphics {gfx.stop();}
    let visual_budget=g.graphics.as_ref().map(|g|g.model_budget()).unwrap_or(json!({}));
    g.finish(&mut trace)?;
    let summary = json!''')
    replace('"model_requests":0,"model_cost":0,"pid":std::process::id()',
        '"model_requests":visual_budget["requests"],"model_reserved_micro_cny":visual_budget["reserved_micro_cny"],"pid":std::process::id()')
    replace('"type":"decision","id":id,"view":view_json(&v)',
        '"type":"decision","id":id,"perception":g.graphics.as_ref().map(|g|g.admission_metadata()),"view":view_json(&v)')
    replace('"type":"controller_aim","id":id,',
        '"type":"controller_aim","id":id,"perception":g.graphics.as_ref().map(|g|g.admission_metadata()),')
    return text
