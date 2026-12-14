use veloren_native_agent::Core;

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let path = std::env::args_os()
        .nth(1)
        .ok_or("Usage: probe.exe <core-dll>")?;
    let mut core = Core::open(path, 6)?;
    let info = core.runtime_info()?;
    println!(
        "Native Agent 0.17.0 / ABI 1.15: 133 exports resolved; runtime capacity={}",
        info.capacity
    );
    core.close()?;
    println!("Runtime destroyed and DLL reference released");
    Ok(())
}
