#pragma once
#include "../Utility_Framework/Core.Minimal.h"
#include <mathematics/matrix4x4.hpp>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

class RenderScene;
class Animator;
class AnimationController;
namespace assets { class ModelAssetGeneration; } // PHASE 3.75 MBC8

// PHASE 13 S1 — 계측 기선.
//
// 이 페이즈의 모든 개선(키 커서·베이크·할당 제거·강등 사다리)은 "빨라졌다"가
// 아니라 "이 수치가 내려갔다"로 판정된다. 그래서 계측이 먼저 들어간다.
//
// ★ 단계를 셋으로 쪼개 재는 이유. 바깥에서 재는 총량은 이미 있다
//   (SceneManager.cpp의 PROFILE_CPU_BEGIN("InternalAnimationUpdateEvent")).
//   그것만으로는 비용이 어디 있는지 말할 수 없고, 지금 이 경로에는 답을 갈라야
//   하는 질문이 하나 걸려 있다 — FlowPool 채택 후 애니메이션 틱이 전용 풀 대비
//   44% 느리게 측정됐고 원인이 규명되지 않았다(ThirdParty/FlowPool/PROVENANCE.md).
//   준비·병렬·커밋을 따로 재고 parallelMs 와 instanceSumMs 를 나란히 두면
//   "일 자체가 느려졌나(instanceSumMs 증가)"와 "분배가 새나(parallelMs 대비
//   instanceSumMs 비율 하락)"가 구별된다. 총량 하나로는 그 둘이 같은 숫자다.
struct AnimationTickMetrics
{
	std::uint64_t sample{};              // 이 스냅샷이 몇 번째 Update 인가
	double        prepareMs{};           // ① 직렬 준비(스냅샷·필터·generation 사본)
	double        parallelMs{};          // ② 병렬 구간 벽시계
	double        commitMs{};            // ③ barrier 뒤 직렬 커밋(포즈 게시·소켓)
	double        totalMs{};             // ①+②+③
	double        instanceSumMs{};       // 인스턴스별 코어 시간 합(②의 내용물)
	std::size_t   animatorsRegistered{}; // 등록부 크기
	std::size_t   animatorsTicked{};     // 실제로 돈 수(필터 통과)
	std::size_t   boneSum{};             // 이번 프레임 평가한 본 수 합
};

// 인스턴스별 실측. §2.2⑧의 태스크별 EMA 는 S5 몫이고, 여기서는 "인스턴스마다
// 비용이 다르다"는 사실 자체를 수치로 남기는 것이 목적이다 — 버짓 배분이
// 성립하려면 그 분산이 먼저 관측돼야 한다.
struct AnimationInstanceCost
{
	std::size_t animatorId{};
	std::size_t bones{};
	double      ms{};
};

class AnimationJob
{
public:
    AnimationJob();
    ~AnimationJob();

    void Update(float deltaTime);

	// I6-B4b — 결정적 표본 진입점(experiment.animtick 게이트 전용). 제품
	// 포즈 함수를 그대로 태워 m_FinalTransforms 팔레트를 내놓는다.
	// 애니메이터 상태(팔레트·시간축)는 복원한다.
	//
	// ★ D4e-1의 legacy 대조 팔은 B4b에서 죽었다 — 재귀 틱이 없어졌으므로
	//   대조할 상대가 없다. 남은 축은 골든 digest(게이트 6b)다.
	// PHASE 3.75 MBC8/MBC9 — 결정적 표본 진입점(animtick 골든). experiment 판은
	// MBC9에서 은퇴했다 — 골든 8042DC1C는 이 typed 판이 낸다.
	bool EvaluateGenerationPose(Animator& animator,
		const assets::ModelAssetGeneration& generation, int clipIndex,
		float time, math::matrix4x4* outPose);
	// K2: 공유 소유 해체 — Animator는 게임/컴포넌트 측이 소유하고, 여기서는
	// 프레임 안에서만 유효한 관찰용 raw 포인터로 추적한다(등록/해제는 Awake/
	// OnDestroy가 this로 직접 호출). 수명 불변식은 AnimationJob.cpp의
	// SnapshotAnimators 주석 참조.
	void RegisterAnimator(Animator* animator);
	void UnregisterAnimator(Animator* animator);
	size_t GetAnimatorCount() const;
	void Finalize();

	// S1 — 마지막 Update 의 읽기 전용 스냅샷. 관측이 제품 경로를 다시 부르지
	// 않는다는 규약은 MBC10(animator.status)과 같다 — 여기서도 계측은 틱이
	// 남긴 값을 읽기만 한다.
	AnimationTickMetrics GetLastTickMetrics() const;
	bool TryGetInstanceCost(std::size_t animatorId, AnimationInstanceCost& outCost) const;
private:
	void PrepareAnimation();
    void CleanUp();
	std::vector<Animator*> SnapshotAnimators();
    void UpdateBones(Animator& animator);

    // I6-B4b — legacy 재귀 틱 3종과 calculAni는 제거됐다(본문 373줄).
    // MBC8 — BlendAni는 틱 뷰 템플릿의 자유 함수(BlendPose)가 됐다.

	// 재생 틱 — 데이터 출처는 typed generation 하나다(구현부 뷰 템플릿 참조).
	void TickGeneration(Animator& animator,
		const assets::ModelAssetGeneration& generation, float deltaT);
	// 프레임 잡 페이로드. 병렬 구간이 받는 원소는 "이미 돌기로 확정된 틱"
	// 하나이고, 그 이상 아무것도 아니다 — 필터도 참조수 증감도 진단도
	// 앞선 직렬 준비가 끝냈다. 근거는 구현부 Update 주석에 있다.
	struct AnimationTick
	{
		Animator* animator;
		// 틱이 도는 동안 generation을 살려 둔다. 사본은 준비 단계에서
		// 만들어지고 이 벡터와 함께 죽으므로, 병렬 구간에는 제어 블록을
		// 건드리는 연산이 하나도 남지 않는다.
		std::shared_ptr<const assets::ModelAssetGeneration> generation;
		float deltaT;
	};
	// 프레임마다 새로 잡지 않으려고 멤버로 둔다. Update는 게임 스레드
	// 하나에서만 불린다.
	std::vector<AnimationTick> m_ticks;

	// S1 계측. m_tickMs 는 m_ticks 와 같은 인덱스이고 워커가 자기 원소만
	// 쓴다(공유 카운터가 없으므로 측정 자체가 경합을 만들지 않는다).
	// 스냅샷 둘은 게임 스레드가 barrier 뒤에서 채우고 CLI 가 읽으므로
	// 뮤텍스로 가린다 — Scene::m_lastAnimatorPoseMetrics 와 같은 양식.
	std::vector<double>                m_tickMs;
	// 걷는 동안에는 잠그지 않는다 — 다 채운 뒤 스냅샷 자리와 한 번에 맞바꾼다.
	std::vector<AnimationInstanceCost> m_costScratch;
	mutable std::mutex                 m_metricsMutex;
	AnimationTickMetrics               m_lastMetrics{};
	std::vector<AnimationInstanceCost> m_lastInstanceCosts;
	std::uint64_t                      m_sampleCount{};

	Core::DelegateHandle m_sceneLoadedHandle;
	Core::DelegateHandle m_sceneUnloadedHandle;
    Core::DelegateHandle m_AnimationUpdateHandle;
    uint32 m_objectSize{};
	mutable std::mutex m_animatorMutex;
	// K2: weak_ptr<Animator>(공유 소유 관찰) → Animator*(프레임-로컬 관찰).
	// Animator가 더 이상 enable_shared_from_this를 상속하지 않으므로 lock()할
	// shared_ptr이 없다 — 등록/해제 시점(Awake/OnDestroy)에 정확히 맞춰
	// 정본을 유지한다.
	std::unordered_map<size_t, Animator*> m_animators;
};

