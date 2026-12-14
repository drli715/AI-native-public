fn main() {
    for (name, value) in veloren_native_agent::wire::layout() {
        println!("{name}\t{value}");
    }
}
