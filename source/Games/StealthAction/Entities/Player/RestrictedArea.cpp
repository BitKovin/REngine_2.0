#include "RestrictedArea.h"

RestrictedArea::RestrictedArea() : AreaBase()
{

	DefaultBrushGroup = BodyType::Area1;

}

void RestrictedArea::FromData(EntityData data)
{
	RestrictionLevel = data.GetPropertyFloat("RestrictionLevel", RestrictionLevel);
}

REGISTER_ENTITY(RestrictedArea, "area_restricted")

// The maps mark restricted places with "area_zone" and its key "type": public, restricted or hostile. A stranger trespasses in
// the last two. Its other keys (factions, access, allow) are not read.
class AreaZone : public RestrictedArea
{
public:
	void FromData(EntityData data)
	{
		RestrictionLevel = data.GetPropertyString("type", "public") == "public" ? 0 : 1;
	}
};

REGISTER_ENTITY(AreaZone, "area_zone")
