/// Choose a two-resource payment. Minimize value paid, then the number of units.
/// With both tied, prefer fewer units of the first resource. Inputs are host quotes.
pub fn least_payment(
    price: f64,
    values: [f64; 2],
    available: [u32; 2],
    unit_limit: u8,
) -> Option<[u32; 2]> {
    if !price.is_finite() || price <= 0.0 || values.iter().any(|v| !v.is_finite() || *v < 0.0) {
        return None;
    }
    let limit = u32::from(unit_limit);
    (0..=available[0].min(limit))
        .flat_map(|first| (0..=available[1].min(limit - first)).map(move |second| [first, second]))
        .filter_map(|counts| {
            let value = values[0] * f64::from(counts[0]) + values[1] * f64::from(counts[1]);
            (value.is_finite() && value >= price).then_some((counts, value))
        })
        .min_by(|(left, a), (right, b)| {
            a.total_cmp(b)
                .then_with(|| left.iter().sum::<u32>().cmp(&right.iter().sum::<u32>()))
        })
        .map(|(counts, _)| counts)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn pays_the_least_affordable_value_within_both_limits() {
        assert_eq!(least_payment(7.0, [4.0, 3.0], [2, 2], 2), Some([1, 1]));
        assert_eq!(least_payment(7.0, [4.0, 3.0], [1, 1], 1), None);
        assert_eq!(least_payment(6.0, [2.0, 3.0], [3, 2], 3), Some([0, 2]));
        assert_eq!(least_payment(4.0, [2.0, 2.0], [2, 2], 2), Some([0, 2]));
    }
}
