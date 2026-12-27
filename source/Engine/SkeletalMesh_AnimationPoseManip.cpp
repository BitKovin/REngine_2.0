#include <SkeletalMesh.hpp>

namespace
{
	const hashed_string RootBoneName("root");

	// One bone of Lerp: translation and scale mixed, rotation slerped.
	glm::mat4 LerpBoneMatrix(const glm::mat4& aMat, const glm::mat4& bMat, float progress)
	{
		// ---------- Decompose A ----------
		glm::vec3 aTrans = glm::vec3(aMat[3]);

		glm::vec3 aScale;
		for (int i = 0; i < 3; i++)
			aScale[i] = glm::length(aMat[i]);

		glm::mat3 aRotMat;
		for (int i = 0; i < 3; i++)
			aRotMat[i] = aMat[i] / aScale[i];

		glm::quat aQuat = glm::quat_cast(aRotMat);

		// ---------- Decompose B ----------
		glm::vec3 bTrans = glm::vec3(bMat[3]);

		glm::vec3 bScale;
		for (int i = 0; i < 3; i++)
			bScale[i] = glm::length(bMat[i]);

		glm::mat3 bRotMat;
		for (int i = 0; i < 3; i++)
			bRotMat[i] = bMat[i] / bScale[i];

		glm::quat bQuat = glm::quat_cast(bRotMat);

		// ---------- Interpolate ----------
		glm::vec3 trans = glm::mix(aTrans, bTrans, progress);
		glm::vec3 scale = glm::mix(aScale, bScale, progress);
		glm::quat quat = glm::slerp(aQuat, bQuat, progress);

		// ---------- Rebuild ----------
		glm::mat3 rotMat = glm::mat3_cast(quat);
		glm::mat3 scaleMat(
			scale.x, 0, 0,
			0, scale.y, 0,
			0, 0, scale.z);

		glm::mat3 rsMat = rotMat * scaleMat;

		mat4 resultMat = glm::mat4(rsMat);
		resultMat[3] = glm::vec4(trans, 1.0f);

		return resultMat;
	}
}

// Same result as a = Lerp(a, b, progress), written into a: bones of both blend (the root takes b's), bones only one
// pose has keep that pose's matrix. Allocates only for bones a lacks.
void AnimationPose::LerpInPlace(AnimationPose& a, const AnimationPose& b, float progress)
{
	auto& out = a.boneTransforms;
	if (&a == &b)
		return;   // every bone blends with itself

	if (progress > 0.995f)
	{
		// a becomes b: values written over a's bones (no reallocation when it has them), bones only a has dropped.
		for (const auto& [bone, bMat] : b.boneTransforms)
			out.insert_or_assign(bone, bMat);
		if (out.size() != b.boneTransforms.size())
		{
			for (auto it = out.begin(); it != out.end();)
				it = b.boneTransforms.find(it->first) == b.boneTransforms.end() ? out.erase(it) : std::next(it);
		}
		return;
	}

	const bool keepA = progress < 0.005f;
	for (const auto& [bone, bMat] : b.boneTransforms)
	{
		auto [it, inserted] = out.try_emplace(bone, bMat);
		if (inserted)
			continue;                      // only in b
		if (bone == RootBoneName)
			it->second = bMat;             // root always from b
		else if (!keepA)
			it->second = LerpBoneMatrix(it->second, bMat, progress);
	}
}

AnimationPose AnimationPose::Lerp(const AnimationPose& a,
	const AnimationPose& b,
	float progress)
{
	if (progress > 0.995f)
		return b;

	AnimationPose result = a;
	LerpInPlace(result, b, progress);
	return result;
}

static glm::mat4 ComputeGlobalTransform(
	const std::unordered_map<hashed_string, glm::mat4>& pose,
	const hashed_string& bone,
	const std::unordered_map<hashed_string, hashed_string>* parentMap)
{
	// if no parent map, assume local == global
	if (!parentMap) {
		auto it = pose.find(bone);
		return (it != pose.end()) ? it->second : glm::mat4(1.0f);
	}

	// accumulate from bone up to root: global = parentLocal * ... * boneLocal
	glm::mat4 global(1.0f);
	hashed_string cur = bone;
	auto it = pose.find(cur);
	if (it == pose.end()) return glm::mat4(1.0f);

	// start with local
	global = it->second;

	// walk up while we have parents in the map and in the pose
	while (true)
	{
		auto pit = parentMap->find(cur);
		if (pit == parentMap->end()) break;
		hashed_string parent = pit->second;
		auto parentPoseIt = pose.find(parent);
		if (parentPoseIt == pose.end()) break;
		// parentLocal * currentGlobal
		global = parentPoseIt->second * global;
		cur = parent;
	}
	return global;
}



struct SkeletonTopology
{
	std::vector<hashed_string> traversal;                     // preorder bone order
	std::unordered_map<hashed_string, int> indexMap;           // name -> index in traversal
	std::vector<int> parentIndex;                               // -1 for root
	std::vector<int> subtreeEnd;                                // inclusive end of subtree range
};

static std::unordered_map<roj::BoneNode*, std::shared_ptr<const SkeletonTopology>> s_topologyCache;
static std::shared_mutex s_topologyMutex;

static std::shared_ptr<const SkeletonTopology> FindOrBuildTopology(roj::BoneNode* rootNode)
{
	{
		std::shared_lock<std::shared_mutex> rlock(s_topologyMutex);
		auto it = s_topologyCache.find(rootNode);
		if (it != s_topologyCache.end()) return it->second;
	}

	std::unique_lock<std::shared_mutex> wlock(s_topologyMutex);
	auto existing = s_topologyCache.find(rootNode);
	if (existing != s_topologyCache.end()) return existing->second; // built by another thread while we waited

	auto topo = std::make_shared<SkeletonTopology>();
	topo->traversal.reserve(256);

	// Parents are kept by index: two nodes can share a name (a mesh object called like a bone), and a parent looked up
	// by name would then be the other node's.
	std::function<void(roj::BoneNode*, int)> build =
		[&](roj::BoneNode* n, int parent) {
		if (!n) return;
		const int index = static_cast<int>(topo->traversal.size());
		topo->traversal.push_back(n->name);
		topo->parentIndex.push_back(parent);
		for (auto& c : n->children) build(const_cast<roj::BoneNode*>(&c), index);
		};
	build(rootNode, -1);

	const int N = (int)topo->traversal.size();
	topo->indexMap.reserve(N * 2);
	for (int i = 0; i < N; ++i) topo->indexMap[topo->traversal[i]] = i;

	// subtreeEnd[i] starts as i, then each node pushes its own subtreeEnd up
	// to its parent. Walking indices high-to-low guarantees a node's own
	// descendants are already folded in before it propagates further up.
	topo->subtreeEnd.resize(N);
	for (int i = 0; i < N; ++i) topo->subtreeEnd[i] = i;
	for (int i = N - 1; i >= 1; --i) {
		int p = topo->parentIndex[i];
		if (topo->subtreeEnd[i] > topo->subtreeEnd[p]) topo->subtreeEnd[p] = topo->subtreeEnd[i];
	}

	s_topologyCache[rootNode] = topo;
	return topo;
}

// Cache entries are never removed, so a topology outlives every caller: callers get a plain pointer, and the skeleton
// a thread asked for last skips the lock and the shared_ptr reference count (bodies of one skeleton ask thousands of
// times a frame, from every worker).
static const SkeletonTopology* GetOrBuildTopology(roj::BoneNode* rootNode)
{
	thread_local roj::BoneNode* lastRoot = nullptr;
	thread_local const SkeletonTopology* lastTopology = nullptr;
	if (rootNode != lastRoot)
	{
		lastTopology = FindOrBuildTopology(rootNode).get();
		lastRoot = rootNode;
	}
	return lastTopology;
}

// Call once per skeleton right after the model finishes loading (e.g. from
// wherever the BoneNode hierarchy gets constructed/parsed). Purely an
// optimization - without this call, the first LayeredLerp for that skeleton
// just builds and caches the topology itself on demand.
void PrewarmSkeletonTopology(roj::BoneNode* rootNode)
{
	if (rootNode) GetOrBuildTopology(rootNode);
}

AnimationPose AnimationPose::LayeredLerp(
	const hashed_string& startBoneName,
	roj::BoneNode* rootNode,
	const AnimationPose& poseA,
	const AnimationPose& poseB,
	float UseWorldSpaceRotation,
	float progress)
{
	AnimationPose out = poseA;
	LayeredLerpInPlace(startBoneName, rootNode, out, poseB, UseWorldSpaceRotation, progress);
	return out;
}

// Same result as poseA = LayeredLerp(..., poseA, poseB, ...), written into poseA. Each bone of the subtree reads its
// A / B matrices before it is written, and the world-space chain reads ancestors outside the subtree, so blending in
// place is exact (poseB may even be poseA).
void AnimationPose::LayeredLerpInPlace(
	const hashed_string& startBoneName,
	roj::BoneNode* rootNode,
	AnimationPose& poseA,
	const AnimationPose& poseB,
	float UseWorldSpaceRotation,
	float progress)
{
	using glm::mat4;
	using glm::vec3;
	using glm::quat;

	auto takeRootFromB = [&]()
	{
		auto rb = poseB.boneTransforms.find(RootBoneName);
		if (rb != poseB.boneTransforms.end()) poseA.boneTransforms[RootBoneName] = mat4(rb->second);
	};

	if (!rootNode) return;
	if (progress <= 0.005f) {
		takeRootFromB();
		return;
	}

	// UseWorldSpaceRotation picks the space the start bone's rotation blends in (0 = local, 1 = world / mesh space);
	// progress is the blend amount in either space. Scaling it by progress would mix the local-space result into
	// every partial blend, swinging the start bone toward pose A's parent chain while a layer fades.
	UseWorldSpaceRotation = glm::clamp(UseWorldSpaceRotation, 0.0f, 1.0f);

	const float EPS_SCALE = 1e-6f;

	// --- Helpers (unchanged from the original) ---
	auto DecomposeLocal = [&](const mat4& m, vec3& outT, vec3& outS, quat& outQ) {
		outT = vec3(m[3]);

		vec3 c0 = vec3(m[0]);
		vec3 c1 = vec3(m[1]);
		vec3 c2 = vec3(m[2]);

		outS.x = glm::length(c0);
		outS.y = glm::length(c1);
		outS.z = glm::length(c2);

		if (outS.x < EPS_SCALE) outS.x = 1.0f;
		if (outS.y < EPS_SCALE) outS.y = 1.0f;
		if (outS.z < EPS_SCALE) outS.z = 1.0f;

		vec3 r0 = c0 / outS.x;
		vec3 r1 = c1 / outS.y;
		vec3 r2 = c2 / outS.z;

		if (glm::length(r0) > EPS_SCALE) r0 = glm::normalize(r0);

		if (glm::length(r1) > EPS_SCALE) {
			r1 = r1 - r0 * glm::dot(r0, r1);
			if (glm::length(r1) > EPS_SCALE) r1 = glm::normalize(r1);
			else {
				r1 = glm::normalize(glm::cross(r0, vec3(0.0f, 0.0f, 1.0f)));
				if (glm::length(r1) < EPS_SCALE) r1 = glm::normalize(glm::cross(r0, vec3(0.0f, 1.0f, 0.0f)));
			}
		}
		else {
			r1 = glm::normalize(glm::cross(r2, r0));
			if (glm::length(r1) < EPS_SCALE) r1 = vec3(0.0f, 1.0f, 0.0f);
		}
		r2 = glm::cross(r0, r1);

		glm::mat3 R;
		R[0] = r0;
		R[1] = r1;
		R[2] = r2;

		outQ = glm::quat_cast(R);
		outQ = glm::normalize(outQ);
		};

	auto ComposeLocal = [&](const vec3& t, const vec3& s, const quat& q) -> mat4 {
		glm::mat3 r = glm::mat3_cast(q);
		glm::mat3 sm(s.x, 0.0f, 0.0f,
			0.0f, s.y, 0.0f,
			0.0f, 0.0f, s.z);
		glm::mat3 rs = r * sm;
		mat4 out = mat4(rs);
		out[3] = glm::vec4(t, 1.0f);
		return out;
		};

	// Rotation-only decompose - for the ancestor chain, where T/S are never
	// needed and would otherwise just be thrown away immediately.
	auto DecomposeRotation = [&](const mat4& m) -> quat {
		vec3 dummyT, dummyS;
		quat q;
		DecomposeLocal(m, dummyT, dummyS, q);
		return q;
		};

	// --- Topology: cached per skeleton, no per-call container copying ---
	const SkeletonTopology* topo = GetOrBuildTopology(rootNode);
	const int N = (int)topo->traversal.size();
	if (N == 0) return;

	auto itStart = topo->indexMap.find(startBoneName);
	if (itStart == topo->indexMap.end()) {
		takeRootFromB();
		return;
	}
	const int startIdx = itStart->second;
	const int subEnd = topo->subtreeEnd[startIdx]; // contiguous [startIdx, subEnd], thanks to preorder layout

	// Seed the output with pose A verbatim. Every bone outside the blend
	// subtree keeps its exact pose-A matrix - no decompose/recompose round
	// trip, and no risk of EPS_SCALE silently clamping an untouched bone's
	// near-zero scale axis to 1.0 (which the original did to every bone,
	// including ones nothing here is actually blending).
	AnimationPose& out = poseA;

	// Ancestor chain (root .. parent(startIdx)), only walked/decomposed when
	// world-space blending is actually in play for this call.
	const bool needWorldChain = (UseWorldSpaceRotation > 0.005f);
	quat parentResultQ(1.0f, 0.0f, 0.0f, 0.0f); // product of pose-A rotations, root -> parent(startIdx)
	quat gqbChain(1.0f, 0.0f, 0.0f, 0.0f);      // product of pose-B rotations, root -> parent(startIdx)

	if (needWorldChain) {
		thread_local std::vector<int> ancestors;
		ancestors.clear();
		for (int p = topo->parentIndex[startIdx]; p != -1; p = topo->parentIndex[p]) ancestors.push_back(p);
		for (auto it = ancestors.rbegin(); it != ancestors.rend(); ++it) { // walk root-first
			const hashed_string& name = topo->traversal[*it];
			quat qa(1.0f, 0.0f, 0.0f, 0.0f), qb(1.0f, 0.0f, 0.0f, 0.0f);
			auto ita = poseA.boneTransforms.find(name);
			auto itb = poseB.boneTransforms.find(name);
			if (ita != poseA.boneTransforms.end()) qa = DecomposeRotation(ita->second);
			if (itb != poseB.boneTransforms.end()) qb = DecomposeRotation(itb->second);
			parentResultQ = glm::normalize(parentResultQ * qa);
			gqbChain = glm::normalize(gqbChain * qb);
		}
	}

	// Blend the start bone + its full subtree - a single contiguous range.
	for (int idx = startIdx; idx <= subEnd; ++idx) {
		const hashed_string& name = topo->traversal[idx];

		mat4 mA(1.0f), mB(1.0f);
		auto ita = poseA.boneTransforms.find(name);
		auto itb = poseB.boneTransforms.find(name);
		if (ita != poseA.boneTransforms.end()) mA = ita->second;
		if (itb != poseB.boneTransforms.end()) mB = itb->second;

		vec3 t_A, s_A, t_B, s_B;
		quat q_A, q_B;
		DecomposeLocal(mA, t_A, s_A, q_A);
		DecomposeLocal(mB, t_B, s_B, q_B);

		vec3 blendedT = glm::mix(t_A, t_B, progress);
		vec3 blendedS = glm::mix(s_A, s_B, progress);
		quat finalLocalQ;

		if (idx == startIdx) {
			quat qa = glm::normalize(q_A);
			quat qb = glm::normalize(q_B);
			if (glm::dot(qa, qb) < 0.0f) qb = -qb;
			quat localModeQ = glm::normalize(glm::slerp(qa, qb, progress));

			if (!needWorldChain) {
				finalLocalQ = localModeQ;
			}
			else {
				// gqa is just parentResultQ * qa - the identity the original's
				// full-skeleton globalQA chain reduces to at this one index.
				quat gqa = glm::normalize(parentResultQ * qa);
				quat gqb = glm::normalize(gqbChain * qb);
				if (glm::dot(gqa, gqb) < 0.0f) gqb = -gqb;
				quat blendedGlobalQ = glm::normalize(glm::slerp(gqa, gqb, progress));

				quat invParent = glm::inverse(parentResultQ);
				quat worldModeQ = glm::normalize(invParent * blendedGlobalQ);

				if (UseWorldSpaceRotation >= 0.995f) {
					finalLocalQ = worldModeQ;
				}
				else {
					quat lm = localModeQ;
					quat wm = worldModeQ;
					if (glm::dot(lm, wm) < 0.0f) wm = -wm;
					finalLocalQ = glm::normalize(glm::slerp(lm, wm, UseWorldSpaceRotation));
				}
			}
		}
		else {
			// Child bones: simple local slerp only, exactly as before.
			quat qa = glm::normalize(q_A);
			quat qb = glm::normalize(q_B);
			if (glm::dot(qa, qb) < 0.0f) qb = -qb;
			finalLocalQ = glm::normalize(glm::slerp(qa, qb, progress));
		}

		out.boneTransforms[name] = ComposeLocal(blendedT, blendedS, finalLocalQ);
	}

	takeRootFromB();
}

AnimationPose AnimationPose::ApplyFABRIK(
	const hashed_string& chainRootName,
	const hashed_string& endEffectorName,
	roj::BoneNode* rootNode,
	const AnimationPose& inputPose,
	const glm::vec3& targetPosition, // model space position
	const glm::quat& targetRotation, // model space rotation
	bool snapRotation,
	int maxIterations,
	float tolerance)
{
	using glm::mat4;
	using glm::vec3;
	using glm::quat;

	// Fast guard
	if (!rootNode) return inputPose;

	// Helpers (same as LayeredLerp)
	auto DecomposeLocal = [](const mat4& m, vec3& outT, vec3& outS, quat& outQ) {
		outT = vec3(m[3]);
		for (int i = 0; i < 3; ++i) outS[i] = glm::length(vec3(m[i]));
		glm::mat3 r;
		for (int i = 0; i < 3; ++i) {
			if (outS[i] != 0.0f) r[i] = vec3(m[i]) / outS[i];
			else r[i] = vec3(m[i]);
		}
		outQ = glm::quat_cast(r);
		};

	auto ComposeLocal = [](const vec3& t, const vec3& s, const quat& q) -> mat4 {
		glm::mat3 r = glm::mat3_cast(q);
		glm::mat3 sm(s.x, 0.0f, 0.0f,
			0.0f, s.y, 0.0f,
			0.0f, 0.0f, s.z);
		glm::mat3 rs = r * sm;
		mat4 out = mat4(rs);
		out[3] = glm::vec4(t, 1.0f);
		return out;
		};

	auto ExtractQuatAndScale = [](const mat4& m, quat& outQ, vec3& outS) {
		for (int i = 0; i < 3; ++i) outS[i] = glm::length(vec3(m[i]));
		glm::mat3 r;
		for (int i = 0; i < 3; ++i) {
			if (outS[i] != 0.0f) r[i] = vec3(m[i]) / outS[i];
			else r[i] = vec3(m[i]);
		}
		outQ = glm::quat_cast(r);
		};

	auto rotationBetweenVectors = [](const vec3& a, const vec3& b) -> quat {
		vec3 v1 = glm::normalize(a);
		vec3 v2 = glm::normalize(b);
		float d = glm::dot(v1, v2);
		if (d >= 1.0f - 1e-6f) {
			return quat(1.0f, 0.0f, 0.0f, 0.0f); // identity
		}
		if (d <= -1.0f + 1e-6f) {
			// 180 degree rotation: pick an orthogonal axis
			vec3 orth = glm::cross(vec3(1, 0, 0), v1);
			if (glm::length2(orth) < 1e-6f) orth = glm::cross(vec3(0, 1, 0), v1);
			orth = glm::normalize(orth);
			return glm::angleAxis(glm::pi<float>(), orth);
		}
		vec3 c = glm::cross(v1, v2);
		quat q;
		q.w = 1.0f + d;
		q.x = c.x;
		q.y = c.y;
		q.z = c.z;
		q = glm::normalize(q);
		return q;
		};

	// --- Shared skeleton topology (built once per skeleton; no per-call copies) ---
	const SkeletonTopology* topo = GetOrBuildTopology(rootNode);
	const std::vector<hashed_string>& traversal = topo->traversal;
	const std::unordered_map<hashed_string, int>& indexMap = topo->indexMap;
	const std::vector<int>& parentIndex = topo->parentIndex;

	int N = (int)traversal.size();
	if (N == 0) return inputPose;

	// --- Build local matrices from inputPose and global transforms ---
	std::vector<mat4> localInput(N, mat4(1.0f));
	for (int i = 0; i < N; ++i) {
		const hashed_string& name = traversal[i];
		auto it = inputPose.boneTransforms.find(name);
		if (it != inputPose.boneTransforms.end()) localInput[i] = it->second;
	}

	// compute globalInput (parent-before-child)
	std::vector<mat4> globalInput(N, mat4(1.0f));
	for (int i = 0; i < N; ++i) {
		int p = parentIndex[i];
		if (p == -1) globalInput[i] = localInput[i];
		else globalInput[i] = globalInput[p] * localInput[i];
	}

	// find chain indices
	auto itRoot = indexMap.find(chainRootName);
	auto itEnd = indexMap.find(endEffectorName);
	if (itRoot == indexMap.end() || itEnd == indexMap.end()) {
		// can't build chain, return inputPose
		return inputPose;
	}

	int rootIdx = itRoot->second;
	int endIdx = itEnd->second;

	// walk from end up to rootIdx, collecting indices
	std::vector<int> chainRev; // from end to root
	int cur = endIdx;
	bool found = false;
	while (cur != -1) {
		chainRev.push_back(cur);
		if (cur == rootIdx) { found = true; break; }
		cur = parentIndex[cur];
	}
	if (!found) {
		// end is not descendant of chainRoot
		return inputPose;
	}

	// reverse to have root -> end
	std::vector<int> chain;
	chain.reserve(chainRev.size());
	for (auto it = chainRev.rbegin(); it != chainRev.rend(); ++it) chain.push_back(*it);

	int M = (int)chain.size();
	if (M < 2) {
		// nothing to move
		return inputPose;
	}

	// prepare positions (global space), original global quats and scales
	std::vector<vec3> positions(M);
	std::vector<quat> originalGlobalQ(M);
	std::vector<vec3> originalGlobalS(M);
	for (int i = 0; i < M; ++i) {
		int idx = chain[i];
		positions[i] = vec3(globalInput[idx][3]);
		ExtractQuatAndScale(globalInput[idx], originalGlobalQ[i], originalGlobalS[i]);
	}

	// lengths between joints
	std::vector<float> lengths(M - 1);
	float totalLength = 0.0f;
	for (int i = 0; i < M - 1; ++i) {
		float d = glm::length(positions[i + 1] - positions[i]);
		lengths[i] = d;
		totalLength += d;
	}

	// distance root->target
	float distRootToTarget = glm::length(targetPosition - positions[0]);

	// FABRIK
	if (distRootToTarget > totalLength) {
		// unreachable: stretch towards target from root
		for (int i = 0; i < M - 1; ++i) {
			vec3 dir = glm::normalize(targetPosition - positions[i]);
			if (!glm::isnan(dir.x) && !glm::isnan(dir.y) && !glm::isnan(dir.z))
				positions[i + 1] = positions[i] + dir * lengths[i];
			else
				positions[i + 1] = positions[i]; // fallback
		}
	}
	else {
		// reachable: iterate
		vec3 rootPos = positions[0];
		for (int iter = 0; iter < maxIterations; ++iter) {
			// forward: set end to target
			positions[M - 1] = targetPosition;
			for (int i = M - 2; i >= 0; --i) {
				float r = glm::length(positions[i + 1] - positions[i]);
				if (r <= 1e-6f) continue;
				float lambda = lengths[i] / r;
				positions[i] = (1.0f - lambda) * positions[i + 1] + lambda * positions[i];
			}
			// backward: set root back
			positions[0] = rootPos;
			for (int i = 0; i < M - 1; ++i) {
				float r = glm::length(positions[i + 1] - positions[i]);
				if (r <= 1e-6f) continue;
				float lambda = lengths[i] / r;
				positions[i + 1] = (1.0f - lambda) * positions[i] + lambda * positions[i + 1];
			}
			// check tolerance on end effector
			float err = glm::length(positions[M - 1] - targetPosition);
			if (err <= tolerance) break;
		}
	}

	// Prepare result arrays: resultLocal (local transforms), resultGlobal (global transforms)
	std::vector<mat4> resultLocal(N);
	std::vector<mat4> resultGlobal(N);

	// initialize resultLocal to input local; resultGlobal to input global for non-chain bones
	for (int i = 0; i < N; ++i) resultLocal[i] = localInput[i];
	for (int i = 0; i < N; ++i) resultGlobal[i] = globalInput[i];

	// We'll update chain joints' global transforms and then compute corresponding local transforms.
	// For computing rotations, use originalGlobalQ and align child direction -> new direction, end effector uses targetRotation.
	// Build a mapping from chain index i -> traversal index idx
	for (int i = 0; i < M; ++i) {
		int traversalIdx = chain[i];
		// compute desired global quaternion
		quat desiredGlobalQ;
		vec3 desiredScale = originalGlobalS[i]; // preserve original global scale
		if (i < M - 1) {
			// has child in chain
			vec3 origChildDir = positions[i + 1] - positions[i];
			vec3 origChildDirFromInput = vec3(globalInput[chain[i + 1]][3]) - vec3(globalInput[chain[i]][3]);
			if (glm::length2(origChildDirFromInput) < 1e-8f) {
				// if original child dir is degenerate, fall back to original global quaternion
				desiredGlobalQ = originalGlobalQ[i];
			}
			else {
				vec3 a = origChildDirFromInput;
				vec3 b = origChildDir;
				if (glm::length2(b) < 1e-8f) {
					// no meaningful new direction; keep original orientation
					desiredGlobalQ = originalGlobalQ[i];
				}
				else {
					quat delta = rotationBetweenVectors(a, b);
					desiredGlobalQ = glm::normalize(delta * originalGlobalQ[i]);
				}
			}
		}
		else {

			if (snapRotation)
			{
				// end effector: set to targetRotation (explicit)
				desiredGlobalQ = targetRotation;
			}

		}

		// compose new global matrix for this joint
		mat4 newGlobal = ComposeLocal(positions[i], desiredScale, desiredGlobalQ);
		resultGlobal[traversalIdx] = newGlobal;
	}

	// Now convert globals back to locals for chain nodes (local = inverse(parentGlobal) * newGlobal)
	for (int i = 0; i < M; ++i) {
		int idx = chain[i];
		int p = parentIndex[idx];
		mat4 parentGlobal = (p == -1) ? mat4(1.0f) : resultGlobal[p];
		// compute local = inverse(parentGlobal) * resultGlobal[idx]
		mat4 invParent = glm::inverse(parentGlobal);
		mat4 newLocal = invParent * resultGlobal[idx];
		resultLocal[idx] = newLocal;
	}

	// Build output pose
	AnimationPose out;
	out.boneTransforms.reserve(N);

	for (int i = 0; i < N; ++i) {
		out.boneTransforms[traversal[i]] = resultLocal[i];
	}

	// Copy any bones in inputPose that are not part of traversal (unlikely) to preserve extras
	for (const auto& kv : inputPose.boneTransforms) {
		// if traversal doesn't have it, keep as-is
		// but traversal covers all bones from rootNode build, so this is defensive
		if (indexMap.find(kv.first) == indexMap.end()) {
			out.boneTransforms[kv.first] = kv.second;
		}
	}

	return out;
}

glm::mat4 AnimationPose::GetModelSpaceTransform(
	const hashed_string& boneName,
	roj::BoneNode* rootNode,
	const AnimationPose& pose)
{
	using glm::mat4;

	if (!rootNode) return mat4(1.0f);

	// --- Shared skeleton topology (built once per skeleton; no per-call copies) ---
	const SkeletonTopology* topo = GetOrBuildTopology(rootNode);
	const std::vector<hashed_string>& traversal = topo->traversal;
	const std::unordered_map<hashed_string, int>& indexMap = topo->indexMap;
	const std::vector<int>& parentIndex = topo->parentIndex;

	// --- find bone index ---
	auto itBone = indexMap.find(boneName);
	if (itBone == indexMap.end()) {
		return mat4(1.0f); // bone not found
	}
	int targetIdx = itBone->second;

	// --- collect chain root->target indices (by following parents) ---
	thread_local std::vector<int> chain;
	chain.clear();
	int cur = targetIdx;
	while (cur != -1) {
		chain.push_back(cur);
		cur = parentIndex[cur];
	}
	// chain currently target->...->root, reverse to root->...->target
	std::reverse(chain.begin(), chain.end());

	// --- multiply local matrices along chain to produce global transform ---
	mat4 global = mat4(1.0f);
	for (int idx : chain) {
		const hashed_string& name = traversal[idx];
		auto itLocal = pose.boneTransforms.find(name);
		mat4 local = (itLocal != pose.boneTransforms.end()) ? itLocal->second : mat4(1.0f);
		global = global * local; // parentGlobal * local -> childGlobal
	}

	return global;
}

// ---- Additive poses -------------------------------------------------------------------------------------

AnimationPose::BoneTRS AnimationPose::DecomposeBone(const glm::mat4& m)
{
	constexpr float MinScale = 1e-6f;
	BoneTRS out;
	out.translation = glm::vec3(m[3]);
	glm::mat3 rotation;
	for (int i = 0; i < 3; ++i)
	{
		const glm::vec3 axis(m[i]);
		const float length = glm::length(axis);
		out.scale[i] = length > MinScale ? length : 1.0f;
		rotation[i] = length > MinScale ? axis / length : axis;
	}
	out.rotation = glm::normalize(glm::quat_cast(rotation));
	return out;
}

glm::mat4 AnimationPose::ComposeBone(const BoneTRS& bone)
{
	glm::mat4 out = glm::mat4_cast(bone.rotation);
	out[0] *= bone.scale.x;
	out[1] *= bone.scale.y;
	out[2] *= bone.scale.z;
	out[3] = glm::vec4(bone.translation, 1.0f);
	return out;
}

namespace
{
	using BoneTRS = AnimationPose::BoneTRS;

	glm::quat LocalRotation(const AnimationPose& pose, const hashed_string& bone)
	{
		auto it = pose.boneTransforms.find(bone);
		return it != pose.boneTransforms.end() ? AnimationPose::DecomposeBone(it->second).rotation : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
	}

	// Model-space rotation of every bone of the topology (preorder: parents first). Bones the pose lacks count as
	// identity, like GetModelSpaceTransform.
	void ModelRotations(const SkeletonTopology& topo, const AnimationPose& pose, std::vector<glm::quat>& out)
	{
		const int count = static_cast<int>(topo.traversal.size());
		out.resize(static_cast<size_t>(count));
		for (int i = 0; i < count; ++i)
		{
			const glm::quat local = LocalRotation(pose, topo.traversal[i]);
			const int parent = topo.parentIndex[i];
			out[static_cast<size_t>(i)] = parent < 0 ? local : glm::normalize(out[static_cast<size_t>(parent)] * local);
		}
	}

	// slerp(identity, q, weight), the short way round.
	glm::quat ScaleRotation(glm::quat q, float weight)
	{
		if (q.w < 0.0f)
			q = -q;
		return weight >= 0.999f ? q : glm::normalize(glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), q, weight));
	}
}

// The difference of a bone is stored as a transform: translation = target - reference, scale = target / reference,
// rotation = target * reference^-1 (local rotations for Local, model-space rotations for Mesh).
void AnimationPose::MakeAdditive(AnimationPose& out, roj::BoneNode* rootNode, const AnimationPose& reference,
	const AnimationPose& target, AdditiveSpace space)
{
	auto& bones = out.boneTransforms;
	if (&out == &reference || &out == &target)
		return;   // the difference needs both inputs intact

	const SkeletonTopology* topo = nullptr;
	thread_local std::vector<glm::quat> referenceModel;
	thread_local std::vector<glm::quat> targetModel;
	if (space == AdditiveSpace::Mesh)
	{
		if (!rootNode)
		{
			bones.clear();
			return;
		}
		topo = GetOrBuildTopology(rootNode);
		ModelRotations(*topo, reference, referenceModel);
		ModelRotations(*topo, target, targetModel);
	}

	auto hasDifference = [&](const hashed_string& bone)
	{
		return target.boneTransforms.find(bone) != target.boneTransforms.end()
			&& reference.boneTransforms.find(bone) != reference.boneTransforms.end()
			&& (topo == nullptr || topo->indexMap.find(bone) != topo->indexMap.end());
	};

	size_t written = 0;
	for (const auto& [bone, targetMatrix] : target.boneTransforms)
	{
		if (!hasDifference(bone))
			continue;

		const BoneTRS a = DecomposeBone(reference.boneTransforms.at(bone));
		const BoneTRS b = DecomposeBone(targetMatrix);
		BoneTRS delta;
		delta.translation = b.translation - a.translation;
		delta.scale = b.scale / a.scale;
		if (topo == nullptr)
		{
			delta.rotation = glm::normalize(b.rotation * glm::inverse(a.rotation));
		}
		else
		{
			const size_t i = static_cast<size_t>(topo->indexMap.at(bone));
			delta.rotation = glm::normalize(targetModel[i] * glm::inverse(referenceModel[i]));
		}

		bones.insert_or_assign(bone, ComposeBone(delta));
		++written;
	}

	// Bones a previous difference had that this one does not.
	if (bones.size() != written)
	{
		for (auto it = bones.begin(); it != bones.end();)
			it = hasDifference(it->first) ? std::next(it) : bones.erase(it);
	}
}

void AnimationPose::ApplyAdditiveInPlace(const hashed_string& startBoneName, roj::BoneNode* rootNode, AnimationPose& pose,
	const AnimationPose& additive, AdditiveSpace space, float weight)
{
	weight = glm::clamp(weight, 0.0f, 1.0f);
	if (!rootNode || weight <= 0.001f || additive.boneTransforms.empty())
		return;

	const SkeletonTopology* topo = GetOrBuildTopology(rootNode);
	auto start = topo->indexMap.find(startBoneName);
	if (start == topo->indexMap.end())
		return;
	const int startIndex = start->second;
	const int subtreeEnd = topo->subtreeEnd[startIndex];   // preorder: the subtree is [startIndex, subtreeEnd]

	// Mesh space: the model rotation of every bone before (base) and after (out) the addition, by topology index - the
	// ancestors of the start bone keep their own.
	thread_local std::vector<glm::quat> baseModel;
	thread_local std::vector<glm::quat> outModel;
	const bool mesh = space == AdditiveSpace::Mesh;
	if (mesh)
	{
		baseModel.resize(topo->traversal.size());
		outModel.resize(topo->traversal.size());
		thread_local std::vector<int> ancestors;
		ancestors.clear();
		for (int p = topo->parentIndex[startIndex]; p != -1; p = topo->parentIndex[p])
			ancestors.push_back(p);
		glm::quat chain(1.0f, 0.0f, 0.0f, 0.0f);
		for (auto it = ancestors.rbegin(); it != ancestors.rend(); ++it)   // root first
		{
			chain = glm::normalize(chain * LocalRotation(pose, topo->traversal[*it]));
			baseModel[static_cast<size_t>(*it)] = chain;
			outModel[static_cast<size_t>(*it)] = chain;
		}
	}

	const glm::quat identity(1.0f, 0.0f, 0.0f, 0.0f);
	for (int index = startIndex; index <= subtreeEnd; ++index)
	{
		const size_t i = static_cast<size_t>(index);
		const int parent = topo->parentIndex[index];
		const bool hasParent = mesh && parent >= 0;   // the model rotations exist only in mesh space
		const glm::quat parentBase = hasParent ? baseModel[static_cast<size_t>(parent)] : identity;
		const glm::quat parentOut = hasParent ? outModel[static_cast<size_t>(parent)] : identity;

		auto it = pose.boneTransforms.find(topo->traversal[index]);
		if (it == pose.boneTransforms.end())
		{
			// A bone the pose lacks stays missing; its children see it as identity (GetModelSpaceTransform).
			if (mesh)
			{
				baseModel[i] = parentBase;
				outModel[i] = parentOut;
			}
			continue;
		}

		auto delta = additive.boneTransforms.find(topo->traversal[index]);
		const bool hasDelta = delta != additive.boneTransforms.end();
		if (!mesh && !hasDelta)
			continue;

		BoneTRS local = DecomposeBone(it->second);
		BoneTRS change;
		if (hasDelta)
			change = DecomposeBone(delta->second);
		const glm::quat turn = hasDelta ? ScaleRotation(change.rotation, weight) : identity;

		if (mesh)
		{
			const glm::quat base = glm::normalize(parentBase * local.rotation);
			const glm::quat turned = glm::normalize(turn * base);
			baseModel[i] = base;
			outModel[i] = turned;
			if (!hasDelta && parentBase == parentOut)
				continue;   // neither this bone nor anything above it turned
			local.rotation = glm::normalize(glm::inverse(parentOut) * turned);
		}
		else
		{
			local.rotation = glm::normalize(turn * local.rotation);
		}

		if (hasDelta)
		{
			local.translation += change.translation * weight;
			local.scale *= glm::mix(glm::vec3(1.0f), change.scale, weight);
		}
		it->second = ComposeBone(local);
	}
}

// ---- Model-space edits ------------------------------------------------------------------------------------

namespace
{
	glm::mat4 LocalMatrix(const AnimationPose& pose, const hashed_string& bone)
	{
		auto it = pose.boneTransforms.find(bone);
		return it != pose.boneTransforms.end() ? it->second : glm::mat4(1.0f);
	}

	// Model-space matrix of every bone of the topology (preorder: parents first).
	void ModelTransforms(const SkeletonTopology& topo, const AnimationPose& pose, std::vector<glm::mat4>& out)
	{
		const int count = static_cast<int>(topo.traversal.size());
		out.resize(static_cast<size_t>(count));
		for (int i = 0; i < count; ++i)
		{
			const glm::mat4 local = LocalMatrix(pose, topo.traversal[i]);
			const int parent = topo.parentIndex[i];
			out[static_cast<size_t>(i)] = parent < 0 ? local : out[static_cast<size_t>(parent)] * local;
		}
	}

	// The bone's local transform with a new rotation; translation and scale stay, so the bone keeps its length.
	void SetLocalRotation(AnimationPose& pose, const hashed_string& bone, const glm::quat& rotation)
	{
		AnimationPose::BoneTRS local = AnimationPose::DecomposeBone(LocalMatrix(pose, bone));
		local.rotation = glm::normalize(rotation);
		pose.boneTransforms[bone] = AnimationPose::ComposeBone(local);
	}
}

void AnimationPose::GetModelSpaceTransforms(roj::BoneNode* rootNode, const AnimationPose& pose,
	std::unordered_map<hashed_string, glm::mat4>& out)
{
	out.clear();
	if (!rootNode)
		return;

	const SkeletonTopology* topo = GetOrBuildTopology(rootNode);
	thread_local std::vector<glm::mat4> model;
	ModelTransforms(*topo, pose, model);

	out.reserve(model.size());
	for (size_t i = 0; i < model.size(); ++i)
		out[topo->traversal[i]] = model[i];
}

void AnimationPose::ApplyTwoBoneIKInPlace(roj::BoneNode* rootNode, AnimationPose& pose,
	const hashed_string& upper, const hashed_string& middle, const hashed_string& end,
	const glm::vec3& targetPosition, float weight, const glm::quat* endModelRotation)
{
	weight = glm::clamp(weight, 0.0f, 1.0f);
	if (!rootNode || weight <= 0.0f)
		return;

	const SkeletonTopology* topo = GetOrBuildTopology(rootNode);
	auto upperIt = topo->indexMap.find(upper);
	auto middleIt = topo->indexMap.find(middle);
	auto endIt = topo->indexMap.find(end);
	if (upperIt == topo->indexMap.end() || middleIt == topo->indexMap.end() || endIt == topo->indexMap.end())
		return;

	const int upperIndex = upperIt->second;
	const int middleIndex = middleIt->second;
	const int endIndex = endIt->second;
	if (topo->parentIndex[middleIndex] != upperIndex || topo->parentIndex[endIndex] != middleIndex)
		return;

	thread_local std::vector<glm::mat4> model;
	ModelTransforms(*topo, pose, model);

	const glm::vec3 a = glm::vec3(model[upperIndex][3]);
	const glm::vec3 b = glm::vec3(model[middleIndex][3]);
	const glm::vec3 c = glm::vec3(model[endIndex][3]);

	const float upperLength = glm::length(b - a);
	const float lowerLength = glm::length(c - b);
	const float targetDistance = glm::length(targetPosition - a);
	if (upperLength < 0.0001f || lowerLength < 0.0001f || targetDistance < 0.0001f)
		return;

	// Never quite straight and never quite folded, so the knee keeps a side to bend to.
	const float reach = glm::clamp(targetDistance, glm::abs(upperLength - lowerLength) + 0.001f,
		upperLength + lowerLength - 0.001f);
	const glm::vec3 toTarget = (targetPosition - a) / targetDistance;

	// The bend direction: the part of the upper bone that is off the line to the target, with the limb first swung from its
	// own line onto that one. Without the swing a nearly straight leg whose foot moves forward would bend backwards.
	const glm::quat swing = glm::length(c - a) > 0.0001f ? glm::rotation(glm::normalize(c - a), toTarget)
		: glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
	const glm::vec3 swungUpper = swing * (b - a);
	glm::vec3 bend = swungUpper - glm::dot(swungUpper, toTarget) * toTarget;
	if (glm::length(bend) < 0.0001f)
		bend = glm::cross(glm::cross(toTarget, c - a), toTarget);
	const float bendLength = glm::length(bend);
	if (bendLength < 0.000001f)
		return;
	bend /= bendLength;

	const float cosUpper = glm::clamp((upperLength * upperLength + reach * reach - lowerLength * lowerLength)
		/ (2.0f * upperLength * reach), -1.0f, 1.0f);
	const glm::vec3 newB = a + upperLength * (cosUpper * toTarget + sqrtf(glm::max(0.0f, 1.0f - cosUpper * cosUpper)) * bend);
	const glm::vec3 newC = a + reach * toTarget;

	const glm::quat upperRotation = DecomposeBone(model[upperIndex]).rotation;
	const glm::quat middleRotation = DecomposeBone(model[middleIndex]).rotation;
	const glm::quat endRotation = DecomposeBone(model[endIndex]).rotation;

	const glm::quat turnUpper = glm::rotation(glm::normalize(b - a), glm::normalize(newB - a));
	const glm::quat turnMiddle = glm::rotation(glm::normalize(turnUpper * (c - b)), glm::normalize(newC - newB));

	const glm::quat newUpper = glm::slerp(upperRotation, glm::normalize(turnUpper * upperRotation), weight);
	const glm::quat newMiddle = glm::slerp(middleRotation, glm::normalize(turnMiddle * turnUpper * middleRotation), weight);
	const glm::quat newEnd = glm::slerp(endRotation, endModelRotation ? *endModelRotation : endRotation, weight);

	const int upperParent = topo->parentIndex[upperIndex];
	const glm::quat parentRotation = upperParent < 0 ? glm::quat(1.0f, 0.0f, 0.0f, 0.0f)
		: DecomposeBone(model[upperParent]).rotation;

	SetLocalRotation(pose, upper, glm::inverse(parentRotation) * newUpper);
	SetLocalRotation(pose, middle, glm::inverse(newUpper) * newMiddle);
	SetLocalRotation(pose, end, glm::inverse(newMiddle) * newEnd);
}

void AnimationPose::SetModelRotationsInPlace(roj::BoneNode* rootNode, AnimationPose& pose,
	const std::unordered_map<hashed_string, glm::quat>& modelRotations,
	const std::unordered_map<hashed_string, float>& weights,
	const hashed_string& rootBone, const glm::mat4& rootModelTransform)
{
	if (!rootNode)
		return;

	const SkeletonTopology* topo = GetOrBuildTopology(rootNode);
	const int count = static_cast<int>(topo->traversal.size());
	thread_local std::vector<glm::mat4> model;
	model.resize(static_cast<size_t>(count));

	for (int i = 0; i < count; ++i)
	{
		const hashed_string& bone = topo->traversal[i];
		const int parent = topo->parentIndex[i];
		const glm::mat4 local = LocalMatrix(pose, bone);
		model[i] = parent < 0 ? local : model[parent] * local;

		// A node that shares its name with a later one does not own the pose entry: writing it would break that bone.
		if (topo->indexMap.at(bone) != i)
			continue;

		const bool isRoot = !rootBone.empty() && bone == rootBone;
		if (isRoot)
		{
			model[i] = rootModelTransform;
		}
		else
		{
			auto listed = modelRotations.find(bone);
			if (listed == modelRotations.end())
				continue;

			auto weight = weights.find(bone);
			BoneTRS transform = DecomposeBone(model[i]);
			transform.rotation = glm::slerp(transform.rotation, listed->second,
				weight == weights.end() ? 1.0f : glm::clamp(weight->second, 0.0f, 1.0f));
			model[i] = ComposeBone(transform);
		}

		glm::mat4 newLocal = parent < 0 ? model[i] : glm::inverse(model[parent]) * model[i];
		if (!isRoot)
			newLocal[3] = local[3];
		pose.boneTransforms[bone] = newLocal;
	}
}
