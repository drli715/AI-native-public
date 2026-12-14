use crate::game_behaviors::*;

#[test]
fn compiled_policies_match_the_cross_game_vectors() {
    let vectors = include_str!("../../../../sdk/strategy-modules/tests/policy-vectors.txt");
    let mut checked = 0;
    for line in vectors
        .lines()
        .filter(|line| !line.is_empty() && !line.starts_with('#'))
    {
        let (name, row) = line.split_once(' ').unwrap();
        let arity = match name {
            "ActivityBudget" | "RecoveryMode" => 4,
            "EquipmentChoice" | "RecipePreparation" | "SustainedUse" | "WaypointPursuit" => 3,
            "InteractionReadiness" => 2,
            "LootRecovery" => continue, // This host retains its equipment on respawn.
            _ => panic!("Unknown policy {name}"),
        };
        assert_eq!(row.split_whitespace().count(), 1 << arity);
        for (mask, expected) in row.split_whitespace().enumerate() {
            let fact = |index: usize| mask & (1 << (arity - index - 1)) != 0;
            let actual = match name {
                "ActivityBudget" => format!(
                    "{:?}",
                    ActivityBudget::choose(fact(0), fact(1), fact(2), fact(3))
                ),
                "EquipmentChoice" => {
                    format!("{:?}", EquipmentChoice::choose(fact(0), fact(1), fact(2)))
                }
                "InteractionReadiness" => {
                    format!("{:?}", InteractionReadiness::choose(fact(0), fact(1)))
                }
                "RecipePreparation" => {
                    format!("{:?}", RecipePreparation::choose(fact(0), fact(1), fact(2)))
                }
                "RecoveryMode" => format!(
                    "{:?}",
                    RecoveryMode::choose(fact(0), fact(1), fact(2), fact(3))
                ),
                "SustainedUse" => format!("{:?}", SustainedUse::choose(fact(0), fact(1), fact(2))),
                "WaypointPursuit" => {
                    format!("{:?}", WaypointPursuit::choose(fact(0), fact(1), fact(2)))
                }
                _ => unreachable!(),
            };
            assert_eq!(actual, expected, "{name} at input {mask}");
            checked += 1;
        }
    }
    assert_eq!(checked, 68);
}
