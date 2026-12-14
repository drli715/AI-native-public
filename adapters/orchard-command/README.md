# Orchard Relay 1.0.0

Original stateful native command game first added for N27, after core freeze.
No game-specific core changes. Eight typed observations and one mapped capability
cover movement, picking, delivery, role-specific repair and healing. The game owns
world snapshots and bounded receipts; Agent memory remains in the separate SDK.
Public C ABI and NAD1/NAP1/NAR1 protocol. This trusted local pipe is owned by the
controller, which registers four identities in actor order; no remote service.
Full tested instructions and qualifications: `docs/NATIVE_AGENT_RELEASE_V1.md`.
