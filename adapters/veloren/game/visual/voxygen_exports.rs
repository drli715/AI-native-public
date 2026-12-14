// Re-export only the existing Voxygen frontend initialization/systems.
// This reproducible overlay does not change physics, AI, shaders or game authority.
pub use ecs::{
    init as native_agent_render_init,
    sys::add_local_systems as native_agent_local_systems,
};

pub fn native_agent_render_position(
    world: &specs::World,
    entity: specs::Entity,
) -> Option<[f32; 3]> {
    use specs::WorldExt;
    world
        .read_storage::<ecs::comp::Interpolated>()
        .get(entity)
        .map(|p| [p.pos.x, p.pos.y, p.pos.z])
}
