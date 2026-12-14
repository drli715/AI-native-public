/// Supplies game-verified maneuvers and actions for the Teammate support tree.
pub(crate) trait SupportTactics {
    type Position;
    type Decision;

    fn evade(&self) -> Option<Self::Decision>;
    fn position(&self) -> Self::Position;
    fn hold_fire(&self) -> bool;
    fn support(&self, position: &Self::Position) -> Option<Self::Decision>;
    fn engage(&self, position: &Self::Position) -> Option<Self::Decision>;
    fn move_only(&self, position: Self::Position) -> Self::Decision;
}

/// Prefer evasion, then teammate support, then direct engagement.
/// A support decision may prepare an action or wait for a safe opportunity.
pub(crate) fn choose_support<T: SupportTactics>(tactics: &T) -> T::Decision {
    if let Some(decision) = tactics.evade() {
        return decision;
    }
    let position = tactics.position();
    if !tactics.hold_fire() {
        if let Some(decision) = tactics.support(&position) {
            return decision;
        }
        if let Some(decision) = tactics.engage(&position) {
            return decision;
        }
    }
    tactics.move_only(position)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::RefCell;

    #[derive(Default)]
    struct Tactics {
        urgent: bool,
        hold_fire: bool,
        assist: bool,
        target_ready: bool,
        calls: RefCell<Vec<&'static str>>,
    }

    impl SupportTactics for Tactics {
        type Position = ();
        type Decision = &'static str;

        fn evade(&self) -> Option<Self::Decision> {
            self.calls.borrow_mut().push("evade");
            self.urgent.then_some("evade")
        }

        fn position(&self) -> Self::Position {
            self.calls.borrow_mut().push("position");
        }

        fn hold_fire(&self) -> bool {
            self.calls.borrow_mut().push("hold-fire");
            self.hold_fire
        }

        fn support(&self, _: &Self::Position) -> Option<Self::Decision> {
            self.calls.borrow_mut().push("support");
            self.assist.then_some("support")
        }

        fn engage(&self, _: &Self::Position) -> Option<Self::Decision> {
            self.calls.borrow_mut().push("engage");
            self.target_ready.then_some("engage")
        }

        fn move_only(&self, _: Self::Position) -> Self::Decision {
            self.calls.borrow_mut().push("move-only");
            "move-only"
        }
    }

    #[test]
    fn urgent_evasion_skips_positioning_and_combat() {
        let tactics = Tactics {
            urgent: true,
            assist: true,
            target_ready: true,
            ..Default::default()
        };
        assert_eq!(choose_support(&tactics), "evade");
        assert_eq!(&*tactics.calls.borrow(), &["evade"]);
    }

    #[test]
    fn hold_fire_keeps_positioning_and_skips_offense() {
        let tactics = Tactics {
            hold_fire: true,
            assist: true,
            target_ready: true,
            ..Default::default()
        };
        assert_eq!(choose_support(&tactics), "move-only");
        assert_eq!(
            &*tactics.calls.borrow(),
            &["evade", "position", "hold-fire", "move-only"]
        );
    }

    #[test]
    fn support_precedes_engagement_and_movement_is_the_fallback() {
        let mut tactics = Tactics {
            assist: true,
            target_ready: true,
            ..Default::default()
        };
        assert_eq!(choose_support(&tactics), "support");
        assert_eq!(
            &*tactics.calls.borrow(),
            &["evade", "position", "hold-fire", "support"]
        );
        tactics.assist = false;
        assert_eq!(choose_support(&tactics), "engage");
        tactics.target_ready = false;
        assert_eq!(choose_support(&tactics), "move-only");
    }
}
