#pragma once

#include "../../Director/NpcSituation.h"
#include "NpcLookAround.h"
#include "NpcSkill.h"

// Looks for a hostile that is out of sight (NPC_AI_DESIGN.md §11.4, §11.5, §12). The roles of a search situation say
// what it does: the checker walks to the original spot and looks round, a searcher walks to the cell it claims on the
// search map, a watcher holds a post by a doorway. All of them look at what the situation says (the edge of what is
// seen next to the most probability, or the doorway), not where the path bends.
class SearchSkill : public NpcSkill
{
public:

	const char* Id() const override { return "search"; }

	float Want(const NpcContext& context) const override;
	void Start(NpcContext& context) override { context.mind.Bark("search_start"); }
	void Update(NpcContext& context) override;
	void Stop(NpcContext& context) override { Reset(); }
	float MinCommit() const override { return 1.0f; }

	json Serialize(double now) const override;
	void Deserialize(const json& data, double now) override;
	std::string Describe(double now) const override;

private:

	NpcRole role = NpcRole::None;   // what it is doing now (for the panel and the checker's look)
	double standingSince = -1.0;    // since when it has been at its destination
	bool reported = false;          // the checker has told the situation it looked
	NpcLookAround look;             // the look-around at the stop, and the glances on the way

	// What one frame of the search works from: the order the Search situation gave and the subject it is about. It is not a member, so
	// nothing of it outlives the frame it was built for.
	struct SearchFrame
	{
		SearchFrame(NpcContext& context, const NpcOrder& order, const std::string& subject)
			: context(context), pursuit(context.profile.pursuit), npc(context.npc), intent(context.intent), now(context.now),
			  order(order), subject(subject)
		{
		}

		NpcContext& context;             // the frame this belongs to, for the calls that take the whole thing

		const NpcPursuitTuning& pursuit;
		NpcBase& npc;
		BodyIntent& intent;
		double now;

		const NpcOrder& order;
		std::string subject;

		bool standing = true;            // it has come to where the situation sent it
	};

	void Reset();

	// The steps of Update, in order.
	void OnRoleChanged(SearchFrame& frame);
	bool FaceWhoItIsMakingOut(SearchFrame& frame);
	void WalkToItsCell(SearchFrame& frame);
	void NoteTheStop(SearchFrame& frame);
	void GlanceToWhatOpens(SearchFrame& frame);
	void LookRoundWhereItStands(SearchFrame& frame);
	void TurnTheBodyToTheLook(SearchFrame& frame);
	void ReportTheCheck(SearchFrame& frame);
};
