// Read-only bounds from the exact cached item mesh and bone matrix used for rendering.
impl FigureMgr {
    pub fn native_agent_item_corners(
        &self,
        world: &specs::World,
        entity: specs::Entity,
        tick: u64,
    ) -> Option<[[f32;3];8]> {
        use specs::WorldExt;
        let bodies=world.read_storage::<common::comp::Body>();
        let Body::Item(body)=*bodies.get(entity)? else {return None};
        let items=world.read_storage::<common::comp::PickupItem>();
        let item_key=items.get(entity).map(|item|ItemKey::from(item.item()));
        let inventory=world.read_storage::<common::comp::Inventory>();
        let model=self.item_model_cache.get_model(
            &self.atlas,body,inventory.get(entity),tick,CameraMode::default(),None,item_key,
        )?;
        let state=self.states.item_states.get(&entity).filter(|state|state.visible())?;
        let bounds=model._bounds;
        let position=state.meta.last_pos?;
        let mut result=[[0.0;3];8];
        let mut i=0;
        for x in [bounds.min.x,bounds.max.x] {
            for y in [bounds.min.y,bounds.max.y] {
                for z in [bounds.min.z,bounds.max.z] {
                    let p=state.computed_skeleton.bone0*anim::vek::Vec4::from_point(anim::vek::Vec3::new(x,y,z));
                    result[i]=[p.x+position.x,p.y+position.y,p.z+position.z];i+=1;
                }
            }
        }
        Some(result)
    }
}
