// Matches Cargo fe63976b util::hex::short_hash(CanonicalUrl).
extern crate rustc_stable_hash;
use std::hash::Hash;
fn main() {
    for url in std::env::args().skip(1) {
        let mut h = rustc_stable_hash::StableSipHasher128::new();
        url.hash(&mut h);
        let bytes = std::hash::Hasher::finish(&h).to_le_bytes();
        println!("{} {}", url, bytes.iter().map(|b|format!("{:02x}",b)).collect::<String>());
    }
}
