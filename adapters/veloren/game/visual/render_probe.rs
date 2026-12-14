//! Native Voxygen renderer initialization probe. No sample/game qualification.
use std::{fs::OpenOptions, io::Write, path::Path, time::Instant};
use veloren_voxygen::{settings::Settings, window::Window};

fn record(path: &Path, phase: &str, start: Instant) -> Result<(), Box<dyn std::error::Error>> {
    let mut out=OpenOptions::new().create(true).append(true).open(path)?;
    writeln!(out,"{:.6} {phase}",start.elapsed().as_secs_f64())?;
    out.flush()?;
    Ok(())
}
fn main() -> Result<(), Box<dyn std::error::Error>> {
    let folder=std::env::args().nth(1).ok_or("Pass a fresh evidence directory")?;
    let path=Path::new(&folder).join("renderer-phases.txt");
    if path.exists() {return Err("Use a fresh cycle".into());}
    let start=Instant::now();
    record(&path,"before-settings",start)?;
    let mut settings=Settings::default();
    settings.graphics.fullscreen.enabled=false;
    settings.graphics.window.size=[1280,720];
    settings.graphics.window.maximised=false;
    record(&path,"before-runtime",start)?;
    let runtime=tokio::runtime::Builder::new_multi_thread().enable_all().worker_threads(4).build()?;
    record(&path,"before-native-window-renderer",start)?;
    let (window,_events)=Window::new(&settings,&runtime)?;
    record(&path,"native-window-renderer-created",start)?;
    let resolution=window.renderer().resolution();
    record(&path,&format!("actual-resolution {} {}",resolution.x,resolution.y),start)?;
    record(&path,"initialization-only-no-rendered-frame",start)?;
    Ok(())
}
