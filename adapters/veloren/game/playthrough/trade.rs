use super::equipment::BowProfile;
use super::*;
use common::{
    comp::{Content, Inventory, LocalizationArg, invite::InviteKind, slot::InvSlotId},
    terrain::SpriteKind,
    trade::{PendingTrade, ReducedInventory, SitePrices, TradeAction, TradePhase, TradeResult},
    uid::IdMaps,
    vol::ReadVol,
};
use std::collections::HashSet;

const POTION: &str = "common.items.consumable.potion_minor";
const HUNTER: &str = "name-custom-village-hunter";
const PAYMENT: [&str; 2] = ["common.items.crafting_ing.twigs", "common.items.log.wood"];
const MAX_UNITS: u8 = 64;
pub(super) const RANGE: f32 = 4.75;
const HUNTER_VIEW_RANGE: f32 = 32.0;

fn trader_profession(content: &Content) -> Option<&str> {
    let profession = match content {
        Content::Localized { key, args, .. } if key == "name-misc-with-alias-template" => {
            match args.get("old_name") {
                Some(LocalizationArg::Content(name)) => name,
                _ => return None,
            }
        }
        name => name,
    };
    match profession {
        Content::Attr(key, _) => Some(key.as_str()),
        _ => None,
    }
}

fn potion_trader(profession: &str) -> bool {
    matches!(
        profession,
        "name-custom-village-merchant"
            | "name-custom-village-herbalist"
            | "name-custom-village-alchemist"
    )
}

fn merchant_entity(
    client: &Client,
    player: Actor,
    uid: Uid,
    range: f32,
    accepts_profession: impl FnOnce(&str) -> bool,
) -> Option<specs::Entity> {
    let ecs = client.state().ecs();
    let entity = ecs.read_resource::<IdMaps>().uid_entity(uid)?;
    let position = ecs.read_storage::<comp::Pos>().get(entity)?.0;
    if position.distance_squared(player.pos) >= range.powi(2)
        || ecs.read_storage::<comp::Alignment>().get(entity) != Some(&comp::Alignment::Npc)
        || !trader_profession(&ecs.read_storage::<comp::Stats>().get(entity)?.name)
            .is_some_and(accepts_profession)
        || comp::is_downed_or_dead(
            ecs.read_storage::<comp::Health>().get(entity),
            ecs.read_storage::<comp::CharacterState>().get(entity),
        )
    {
        return None;
    }
    let eye = player.pos + Vec3::unit_z() * 1.45;
    let chest = position + Vec3::unit_z();
    let terrain = client.state().terrain();
    let (distance, obstruction) = terrain
        .ray(eye, chest)
        .until(|block| block.is_solid())
        .max_iter(128)
        .cast();
    (matches!(obstruction, Ok(None)) && distance >= eye.distance(chest)).then_some(entity)
}

fn potion_slot(inventory: &Inventory) -> Option<InvSlotId> {
    inventory.slots_with_id().find_map(|(slot, item)| {
        let item = item.as_ref()?;
        (item.amount() > 0 && item.item_definition_id().itemdef_id() == Some(POTION))
            .then_some(slot)
    })
}

pub(super) fn potion_merchant(
    client: &Client,
    player: Actor,
    attempted: &HashSet<u64>,
    range: f32,
) -> Option<(Uid, Vec3<f32>)> {
    let ecs = client.state().ecs();
    let ids = ecs.read_storage::<Uid>();
    let positions = ecs.read_storage::<comp::Pos>();
    let inventories = ecs.read_storage::<Inventory>();
    (&ecs.entities(), &ids, &positions, &inventories)
        .join()
        .filter(|(_, uid, position, _)| {
            !attempted.contains(&uid.0.get())
                && position.0.distance_squared(player.pos) < range.powi(2)
        })
        .filter(|(_, uid, _, inventory)| {
            potion_slot(inventory).is_some()
                && merchant_entity(client, player, **uid, range, potion_trader).is_some()
        })
        .min_by(|a, b| {
            a.2.0
                .distance_squared(player.pos)
                .total_cmp(&b.2.0.distance_squared(player.pos))
        })
        .map(|(_, uid, position, _)| (*uid, position.0))
}

#[derive(Clone, Copy)]
pub(super) struct HunterBowOffer {
    pub(super) hunter: Uid,
    pub(super) bow: BowProfile,
    slot: InvSlotId,
    active: BowProfile,
}

fn stronger_stock(
    inventory: &Inventory,
    active: BowProfile,
) -> impl Iterator<Item = (InvSlotId, BowProfile)> + '_ {
    inventory
        .slots_with_id()
        .filter_map(|(slot, item)| {
            let item = item.as_ref().filter(|item| item.amount() > 0)?;
            Some((slot, BowProfile::from_item(item)?))
        })
        .filter(move |(_, bow)| bow.is_upgrade_over(active))
}

pub(super) fn hunter_bow_in_range(
    client: &Client,
    player: Actor,
    active: BowProfile,
    attempted: &HashSet<(u64, u64)>,
) -> Option<HunterBowOffer> {
    hunter_bow_within(client, player, active, attempted, RANGE).map(|(offer, _)| offer)
}

pub(super) fn visible_hunter_bow(
    client: &Client,
    player: Actor,
    active: BowProfile,
    attempted: &HashSet<(u64, u64)>,
) -> Option<(HunterBowOffer, Vec3<f32>)> {
    hunter_bow_within(client, player, active, attempted, HUNTER_VIEW_RANGE)
}

fn hunter_bow_within(
    client: &Client,
    player: Actor,
    active: BowProfile,
    attempted: &HashSet<(u64, u64)>,
    range: f32,
) -> Option<(HunterBowOffer, Vec3<f32>)> {
    let ecs = client.state().ecs();
    let uids = ecs.read_storage::<Uid>();
    let positions = ecs.read_storage::<comp::Pos>();
    let inventories = ecs.read_storage::<Inventory>();
    (&ecs.entities(), &uids, &positions, &inventories)
        .join()
        .filter_map(|(_, hunter, position, inventory)| {
            let distance = position.0.distance_squared(player.pos);
            if distance >= range.powi(2) {
                return None;
            }
            merchant_entity(client, player, *hunter, range, |profession| {
                profession == HUNTER
            })?;
            let (slot, bow) = stronger_stock(inventory, active)
                .filter(|(_, bow)| !attempted.contains(&(hunter.0.get(), bow.item_hash)))
                .max_by(|(_, a), (_, b)| a.throughput().total_cmp(&b.throughput()))?;
            Some((
                distance,
                HunterBowOffer {
                    hunter: *hunter,
                    bow,
                    slot,
                    active,
                },
                position.0,
            ))
        })
        .min_by(|(a, _, _), (b, _, _)| a.total_cmp(b))
        .map(|(_, offer, position)| (offer, position))
}

/// Counts visible Hunters and their qualifying sale slots, including previously tried stock.
pub(super) fn visible_hunters(
    client: &Client,
    player: Actor,
    active: BowProfile,
) -> (usize, usize) {
    let ecs = client.state().ecs();
    let uids = ecs.read_storage::<Uid>();
    let positions = ecs.read_storage::<comp::Pos>();
    let inventories = ecs.read_storage::<Inventory>();
    (&uids, &positions)
        .join()
        .filter(|(_, pos)| pos.0.distance_squared(player.pos) < HUNTER_VIEW_RANGE.powi(2))
        .filter_map(|(uid, _)| {
            merchant_entity(client, player, *uid, HUNTER_VIEW_RANGE, |profession| {
                profession == HUNTER
            })
        })
        .fold((0, 0), |(hunters, slots), entity| {
            let available = inventories
                .get(entity)
                .map_or(0, |inv| stronger_stock(inv, active).count());
            (hunters + 1, slots + available)
        })
}

#[derive(Clone, Copy)]
enum StockTarget {
    MinorPotion,
    HunterBow(HunterBowOffer),
}

impl StockTarget {
    fn accepts_profession(self, profession: &str) -> bool {
        match self {
            Self::MinorPotion => potion_trader(profession),
            Self::HunterBow(_) => profession == HUNTER,
        }
    }

    fn matches_item(self, item: &comp::Item) -> bool {
        match self {
            Self::MinorPotion => item.item_definition_id().itemdef_id() == Some(POTION),
            Self::HunterBow(offer) => BowProfile::from_item(item) == Some(offer.bow),
        }
    }

    fn slot(self, inventory: &Inventory) -> Option<InvSlotId> {
        match self {
            Self::MinorPotion => potion_slot(inventory),
            Self::HunterBow(offer) => inventory
                .get(offer.slot)
                .filter(|item| item.amount() > 0 && self.matches_item(item))
                .map(|_| offer.slot),
        }
    }

    fn owned_count(self, game: &NativeGame, sample: Authority) -> Option<u32> {
        match self {
            Self::MinorPotion => Some(stock(sample)[0]),
            Self::HunterBow(_) => Some(
                game.client
                    .inventories()
                    .get(game.client.entity())?
                    .slots()
                    .flatten()
                    .filter(|item| self.matches_item(item))
                    .map(comp::Item::amount)
                    .sum(),
            ),
        }
    }
}

fn stock(sample: Authority) -> [u32; 3] {
    [SpriteKind::PotionMinor, SpriteKind::Twigs, SpriteKind::Wood].map(|sprite| {
        let index = progression::SUPPLIES
            .iter()
            .position(|(kind, _)| *kind == sprite)
            .expect("authority samples the stock trade items");
        sample.supplies[index]
    })
}

struct Quote {
    expected: PendingTrade,
    payment: [u32; 2],
    terms: [f32; 2],
    target: StockTarget,
}

fn current_terms(
    prices: &SitePrices,
    expected: &PendingTrade,
    ours: &Inventory,
    theirs: &Inventory,
) -> Option<[f32; 2]> {
    let reduced = [
        Some(ReducedInventory::from(ours)),
        Some(ReducedInventory::from(theirs)),
    ];
    let payment = prices.balance(&expected.offers, &reduced, 0, true)?;
    let price = prices.balance(&expected.offers, &reduced, 1, false)?;
    (payment.is_finite() && price.is_finite() && price > 0.0 && payment >= price)
        .then_some([payment, price])
}

fn quote(
    trade: &PendingTrade,
    prices: &SitePrices,
    ours: &Inventory,
    theirs: &Inventory,
    owned: [u32; 3],
    target: StockTarget,
) -> Option<Quote> {
    let wanted = target.slot(theirs)?;
    let reduced = [
        Some(ReducedInventory::from(ours)),
        Some(ReducedInventory::from(theirs)),
    ];
    let mut expected = trade.clone();
    expected.offers[1].insert(wanted, 1);
    let price = prices.balance(&expected.offers, &reduced, 1, false)?;
    if !price.is_finite() || price <= 0.0 {
        return None;
    }
    let stacks = PAYMENT.map(|definition| {
        ours.slots_with_id()
            .filter_map(|(slot, item)| {
                let item = item.as_ref()?;
                (item.item_definition_id().itemdef_id() == Some(definition) && item.amount() > 0)
                    .then_some((slot, item.amount()))
            })
            .collect::<Vec<_>>()
    });
    let mut values = [0.0_f64; 2];
    let mut available = [0; 2];
    for (kind, slots) in stacks.iter().enumerate() {
        if let Some(&(slot, _)) = slots.first() {
            expected.offers[0].insert(slot, 1);
            let unit = prices.balance(&expected.offers, &reduced, 0, true)?;
            expected.offers[0].clear();
            if unit.is_finite() && unit > 0.0 {
                values[kind] = f64::from(unit);
                available[kind] = slots
                    .iter()
                    .map(|(_, quantity)| (*quantity).min(u32::from(MAX_UNITS)))
                    .sum::<u32>()
                    .min(owned[kind + 1])
                    .min(u32::from(MAX_UNITS));
            }
        }
    }
    let payment = crate::barter_payment::least_payment(f64::from(price), values, available, MAX_UNITS)?;
    for (slots, mut remaining) in stacks.iter().zip(payment) {
        for (slot, owned) in slots {
            let count = remaining.min(*owned);
            if count == 0 {
                break;
            }
            expected.offers[0].insert(*slot, count);
            remaining -= count;
        }
    }
    let terms = current_terms(prices, &expected, ours, theirs)?;
    Some(Quote {
        expected,
        payment,
        terms,
        target,
    })
}

impl Quote {
    fn same_items_and_prices(
        &self,
        prices: &SitePrices,
        ours: &Inventory,
        theirs: &Inventory,
    ) -> bool {
        let mut payment = [0_u32; 2];
        for (slot, quantity) in &self.expected.offers[0] {
            let Some(item) = ours.get(*slot).filter(|item| item.amount() >= *quantity) else {
                return false;
            };
            let definition = item.item_definition_id();
            let Some(kind) = PAYMENT
                .iter()
                .position(|key| definition.itemdef_id() == Some(*key))
            else {
                return false;
            };
            payment[kind] += quantity;
        }
        payment == self.payment
            && self.expected.offers[1].iter().all(|(slot, quantity)| {
                theirs.get(*slot).is_some_and(|item| {
                    item.amount() >= *quantity && self.target.matches_item(item)
                })
            })
            && current_terms(prices, &self.expected, ours, theirs) == Some(self.terms)
    }
}

/// Attempt one stock trade using only ticks remaining in the caller's town restock.
pub(super) fn barter_minor_potion(
    game: &mut NativeGame,
    player: Actor,
    merchant: Uid,
    remaining_restock_ticks: u64,
    trace: &mut Trace,
) -> Result<(u64, bool)> {
    barter_stock(
        game,
        player,
        merchant,
        StockTarget::MinorPotion,
        remaining_restock_ticks,
        trace,
    )
}

/// Buy the same bow already observed in the nearby Hunter's sale inventory.
pub(super) fn barter_hunter_bow(
    game: &mut NativeGame,
    player: Actor,
    offer: HunterBowOffer,
    remaining_restock_ticks: u64,
    trace: &mut Trace,
) -> Result<(u64, bool)> {
    barter_stock(
        game,
        player,
        offer.hunter,
        StockTarget::HunterBow(offer),
        remaining_restock_ticks,
        trace,
    )
}

fn barter_stock(
    game: &mut NativeGame,
    player: Actor,
    merchant: Uid,
    target: StockTarget,
    remaining_restock_ticks: u64,
    trace: &mut Trace,
) -> Result<(u64, bool)> {
    let limit = remaining_restock_ticks.min(150);
    let before = game.authority()?;
    let Some(actual) = before
        .player
        .filter(|actor| actor.uid == player.uid && actor.alive && actor.grounded)
    else {
        return Ok((0, false));
    };
    let Some(ours) = game.client.uid() else {
        return Ok((0, false));
    };
    if limit < 24
        || !player.grounded
        || player.health.min(actual.health) < 55.0
        || game.client.is_trading()
        || game.client.pending_invites().contains(&merchant)
        || game
            .recent_threat
            .is_some_and(|threat| before.tick.saturating_sub(threat.tick) <= 60)
        || merchant_entity(&game.client, player, merchant, RANGE, |name| {
            target.accepts_profession(name)
        })
        .is_none_or(|entity| {
            game.client
                .inventories()
                .get(entity)
                .and_then(|inventory| target.slot(inventory))
                .is_none()
        })
    {
        return Ok((0, false));
    }
    let owned = stock(before);
    if owned[1] == 0 && owned[2] == 0 {
        return Ok((0, false));
    }
    if let StockTarget::HunterBow(offer) = target
        && (before.bow != Some(offer.active)
            || equipment::equipped_bow(game.client.state().ecs(), game.client.entity())
                != Some(offer.active))
    {
        return Ok((0, false));
    }
    let Some(owned_item) = target.owned_count(game, before) else {
        return Ok((0, false));
    };
    let parties = [ours, merchant];
    trace.add(match target {
        StockTarget::MinorPotion => json!({"type":"native_trade_requested","server_tick":before.tick,
            "uid":player.uid,"merchant_uid":merchant.0.get(),"definition":POTION}),
        StockTarget::HunterBow(offer) => json!({"type":"native_bow_trade_requested","server_tick":before.tick,
            "uid":player.uid,"hunter_uid":merchant.0.get(),"active":offer.active.record(),"candidate":offer.bow.record()}),
    })?;
    game.client.send_invite(merchant, InviteKind::Trade);
    let mut accepted_mutate = false;
    let mut accepted_review = false;
    let mut completed = false;
    let mut plan: Option<Quote> = None;
    let mut trade_id = None;
    let mut used = 0;
    let mut reason = "timeout";

    for elapsed in 1..=limit {
        used = elapsed;
        let events = game.tick(comp::ControllerInputs::default())?;
        let sample = game.authority()?;
        let damaged = events.iter().any(|event| {
            matches!(event,
            veloren_client::Event::Outcome(Outcome::HealthChange { info, .. })
                if info.target == ours && info.amount < 0.0)
        });
        if damaged
            || sample.player.is_none_or(|actor| {
                actor.uid != player.uid || !actor.alive || actor.health < actual.health
            })
        {
            reason = "player_took_damage_or_became_unavailable";
            break;
        }
        for event in events {
            if let veloren_client::Event::TradeComplete { result, trade } = event
                && trade.parties == parties
            {
                completed = result == TradeResult::Completed
                    && accepted_review
                    && plan
                        .as_ref()
                        .is_some_and(|plan| trade.offers == plan.expected.offers);
                if !completed {
                    reason = "native_trade_unconfirmed";
                }
            }
        }
        if completed {
            let plan = plan.as_ref().expect("completed trade has an offer");
            let after = stock(sample);
            if sample.tick > before.tick
                && let Some(after_item) = target.owned_count(game, sample)
                && owned_item.checked_add(1) == Some(after_item)
                && owned[1].checked_sub(plan.payment[0]) == Some(after[1])
                && owned[2].checked_sub(plan.payment[1]) == Some(after[2])
            {
                trace.add(match target {
                    StockTarget::MinorPotion => json!({"type":"native_trade_confirmed","server_tick":sample.tick,
                        "uid":player.uid,"merchant_uid":merchant.0.get(),"definition":POTION,
                        "before":owned_item,"after":after_item,"twigs_paid":plan.payment[0],"wood_paid":plan.payment[1],
                        "payment_value":plan.terms[0],"potion_value":plan.terms[1]}),
                    StockTarget::HunterBow(offer) => json!({"type":"native_bow_trade_confirmed","server_tick":sample.tick,
                        "uid":player.uid,"hunter_uid":merchant.0.get(),"bow":offer.bow.record(),
                        "carried_before":owned_item,"carried_after":after_item,"twigs_paid":plan.payment[0],"wood_paid":plan.payment[1],
                        "payment_value":plan.terms[0],"bow_value":plan.terms[1]}),
                })?;
                return Ok((used, true));
            }
            reason = "authoritative_inventory_delta_unconfirmed";
            continue;
        }
        let Some((id, current, prices)) = game.client.pending_trade().clone() else {
            if trade_id.is_some() {
                break;
            }
            continue;
        };
        if current.parties != parties || trade_id.is_some_and(|previous| previous != id) {
            reason = "unexpected_trade_identity";
            break;
        }
        trade_id = Some(id);
        let Some(prices) = prices else {
            reason = "missing_site_prices";
            break;
        };
        let Some(entity) = game.player().and_then(|actor| {
            merchant_entity(&game.client, actor, merchant, RANGE, |name| {
                target.accepts_profession(name)
            })
        }) else {
            reason = "merchant_unavailable";
            break;
        };
        let inventories = game.client.inventories();
        let (Some(bag), Some(stock)) = (
            inventories.get(game.client.entity()),
            inventories.get(entity),
        ) else {
            reason = "inventory_unavailable";
            break;
        };
        if let Some(plan) = &plan {
            if !plan.same_items_and_prices(&prices, bag, stock)
                || current
                    .offers
                    .iter()
                    .zip(&plan.expected.offers)
                    .any(|(actual, expected)| {
                        actual.iter().any(|(slot, quantity)| {
                            *quantity == 0
                                || expected
                                    .get(slot)
                                    .is_none_or(|expected| quantity > expected)
                        })
                    })
            {
                reason = "items_prices_or_offers_changed";
                break;
            }
            if current.phase == TradePhase::Review
                && (!accepted_mutate || current.offers != plan.expected.offers)
            {
                reason = "unexpected_review_offer";
                break;
            }
            drop(inventories);
            if current.offers == plan.expected.offers && current.accept_flags[1] {
                match current.phase {
                    TradePhase::Mutate if !accepted_mutate => {
                        game.client
                            .perform_trade_action(TradeAction::Accept(TradePhase::Mutate));
                        accepted_mutate = true;
                    }
                    TradePhase::Review if !accepted_review => {
                        game.client
                            .perform_trade_action(TradeAction::Accept(TradePhase::Review));
                        accepted_review = true;
                    }
                    _ => {}
                }
            }
        } else {
            if current.phase != TradePhase::Mutate || !current.is_empty_trade() {
                reason = "trade_did_not_start_empty";
                break;
            }
            let candidate = quote(&current, &prices, bag, stock, owned, target);
            drop(inventories);
            let Some(candidate) = candidate else {
                reason = "no_positive_affordable_offer";
                break;
            };
            for (party, offers) in candidate.expected.offers.iter().enumerate() {
                for (&item, &quantity) in offers {
                    game.client.perform_trade_action(TradeAction::AddItem {
                        item,
                        quantity,
                        ours: party == 0,
                    });
                }
            }
            plan = Some(candidate);
        }
    }
    if game
        .client
        .pending_trade()
        .as_ref()
        .is_some_and(|(id, trade, _)| {
            trade.parties == parties && trade_id.is_none_or(|ours| ours == *id)
        })
    {
        game.client.perform_trade_action(TradeAction::Decline);
    }
    let stopped_tick = game.authority()?.tick;
    trace.add(match target {
        StockTarget::MinorPotion => json!({"type":"native_trade_stopped","server_tick":stopped_tick,
            "uid":player.uid,"merchant_uid":merchant.0.get(),"reason":reason,"elapsed_client_ticks":used}),
        StockTarget::HunterBow(offer) => json!({"type":"native_bow_trade_stopped","server_tick":stopped_tick,
            "uid":player.uid,"hunter_uid":merchant.0.get(),"item_hash":offer.bow.item_hash,
            "reason":reason,"elapsed_client_ticks":used}),
    })?;
    Ok((used, false))
}
