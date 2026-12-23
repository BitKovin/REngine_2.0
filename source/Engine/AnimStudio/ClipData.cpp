#include "ClipData.h"

#include <algorithm>

float SampleCurve(const FloatCurve& curve, float time)
{
	if (curve.keys.empty()) return 0.0f;

	const auto next = std::upper_bound(curve.keys.begin(), curve.keys.end(), time,
		[](float t, const CurveKey& key) { return t < key.time; });

	if (next == curve.keys.begin()) return curve.keys.front().value;
	if (next == curve.keys.end()) return curve.keys.back().value;

	const CurveKey& a = *(next - 1);
	const CurveKey& b = *next;

	if (a.mode == CurveMode::Step) return a.value;

	float share = (time - a.time) / (b.time - a.time);

	if (a.mode == CurveMode::Smooth)
		share = share * share * (3.0f - 2.0f * share);

	return a.value + (b.value - a.value) * share;
}

bool IsInContact(const FootContact& contact, float time)
{
	if (contact.start <= contact.end)
		return time >= contact.start && time <= contact.end;

	return time >= contact.start || time <= contact.end;
}
