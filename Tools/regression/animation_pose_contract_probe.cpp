// PHASE 13 — 포즈 샘플러 계약 프로브
//
// ── 왜 이것이 필요한가 ──
//
// 이 페이즈의 S2'(키 커서 · 채널 테이블 베이크 · 할당 제거)는 **포즈 산술이
// 도는 자리를 직접 고쳐 쓴다**. 그런데 착수 시점에 포즈를 잠그는 장치가
// 저장소에 하나도 없었다 — 9-14 정찰이 "animtick 골든이 잠근다"고 적었지만
// 그 명령은 은퇴했고, 그래서 EvaluateGenerationPose 는 호출자 0인 제품
// 함수였다(설계 문서 §1.4 정정). 비교할 기준 없이 산술을 고치면 "화면은
// 비슷한데 값이 달라진" 상태를 아무도 못 본다.
//
// ── 왜 명령이 아니라 프로브인가 ──
//
// 여기서 재는 것은 합성 입력에 대한 순수 함수의 출력이다. 라이브 씬도, 자산도,
// GPU도 필요 없다. 그런 검사를 CLI registry 에 올리면 골든 행·descriptor·
// help 줄·서명 이행이 영구 비용으로 따라붙는다. 저장소의 선례를 따른다
// (mathematics_contract_probe · hashing_string_contract_probe).
//
// ── 이 프로브의 성격: 규정이 아니라 **현상 고정**이다 ──
//
// 아래 단정 상당수는 "이렇게 되어야 옳다"가 아니라 "지금 이렇게 동작한다"를
// 박은 것이다. 특히 셋은 개선 대상으로 이미 문서에 올라 있다:
//
//   · 마지막 키를 지나면 클램프가 아니라 **외삽**한다(아래 S3).
//   · 스케일은 키의 **x 성분 하나만** 읽어 3축에 같이 쓴다(S5) — 비균등
//     스케일이 표현 자체로 불가능한 이유이고, S2'가 Pose 값 타입에서 푼다.
//   · 보간 구간 경계는 등호 제외다(S2).
//
// 그래서 S2'·S3.5 가 이 값들을 바꾸면 이 프로브는 **빨개지는 것이 정상**이다.
// 그때 할 일은 골든을 의식적으로 갱신하는 것이고, 그 갱신이 곧 "무엇이
// 달라졌는가"의 기록이 된다. 아무 일 없이 통과하는 쪽이 오히려 이상 신호다.
//
// ── 이빨 확인 (2026-09-15) ──
//
//   ① EvaluatePose 에서 부모 누적을 끊었다(`SampleLocal(...) * parentGlobal`
//      → `SampleLocal(...)`) → **2건**: S9 값 단정(15 대신 5)과 다이제스트
//      골든(BCD34505 → 9C2E6085). 값 축과 digest 축이 둘 다 산다.
//   ② SampleUniformScale 의 단일키·Step 분기가 x 대신 y 를 읽게 했다 →
//      **1건**(S6). Linear 분기는 건드리지 않았으므로 그 분기만 정확히
//      붉어졌다 — 어느 가지가 깨졌는지가 단정 이름으로 바로 나온다.
//   ③ LinearIntervalIndex 의 경계를 `<` → `<=` 로 뒤집었다 → **0건, 초록**.
//      이것은 프로브의 구멍이 아니라 **그 변이가 의미상 동치**이기 때문이다:
//      정확히 키 시각에서 두 후보 구간은 같은 값을 낸다(구간 A 의 alpha=1 이
//      구간 B 의 alpha=0 과 같은 키 값이다). Step 도 StepKeyIndex 가 같은
//      보정을 해서 결과가 같다. 즉 샘플러 주석이 말하는 "경계는 등호 제외"
//      규칙은 **관측 가능한 효과가 없다** — 값으로는 잴 수 없는 성질이므로
//      여기서 단정하지 않는다(잴 수 없는 것을 단정하면 거짓 안전이 된다).

#include "Assets/ModelAnimationSampler.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace
{
    int g_checks = 0;
    int g_failures = 0;

    void Check(bool condition, const std::string& what)
    {
        ++g_checks;
        if (condition) return;
        ++g_failures;
        std::printf("[POSE CONTRACT] FAIL %s\n", what.c_str());
    }

    void CheckNear(double actual, double expected, double tolerance,
        const std::string& what)
    {
        const bool ok = std::abs(actual - expected) <= tolerance;
        ++g_checks;
        if (ok) return;
        ++g_failures;
        std::printf("[POSE CONTRACT] FAIL %s (actual %.6f, expected %.6f)\n",
            what.c_str(), actual, expected);
    }

    // animator.status 의 팔레트 다이제스트와 같은 양자화·해시다(FNV-1a, 4096
    // 스케일). 같은 규칙을 쓰면 프로브의 골든과 라이브 관측을 나중에 같은
    // 축으로 견줄 수 있다.
    std::uint32_t DigestMatrices(const std::vector<math::matrix4x4>& matrices)
    {
        std::uint32_t digest = 2166136261u;
        for (const math::matrix4x4& matrix : matrices)
        {
            const float* values = &matrix.m[0][0];
            for (int element = 0; element < 16; ++element)
            {
                const std::int32_t quantized = static_cast<std::int32_t>(
                    std::lround(static_cast<double>(values[element]) * 4096.0));
                std::uint32_t bits = static_cast<std::uint32_t>(quantized);
                for (int byte = 0; byte < 4; ++byte)
                {
                    digest ^= (bits >> (byte * 8)) & 0xFFu;
                    digest *= 16777619u;
                }
            }
        }
        return digest;
    }

    assets::ModelAnimationTrack MakeTrack(std::uint32_t bone,
        assets::ModelInterpolationMode mode)
    {
        assets::ModelAnimationTrack track{};
        track.bone = bone;
        track.translationInterpolation = mode;
        track.rotationInterpolation = mode;
        track.scaleInterpolation = mode;
        // t=0 → 0 · t=1 → 10 · t=2 → 20 (x 축으로만 움직인다 — 값이 곧 시간의
        // 선형 함수라 어긋남이 눈에 보인다)
        track.translations.push_back({ 0.0, math::vector3{ 0.0f, 0.0f, 0.0f } });
        track.translations.push_back({ 1.0, math::vector3{ 10.0f, 0.0f, 0.0f } });
        track.translations.push_back({ 2.0, math::vector3{ 20.0f, 0.0f, 0.0f } });
        track.rotations.push_back({ 0.0, math::quaternion::identity() });
        track.rotations.push_back({ 1.0, math::quaternion::identity() });
        track.rotations.push_back({ 2.0, math::quaternion::identity() });
        // 비균등 값을 일부러 넣는다 — x 만 읽는다는 사실이 단정에 걸리도록.
        track.scales.push_back({ 0.0, math::vector3{ 1.0f, 5.0f, 9.0f } });
        track.scales.push_back({ 1.0, math::vector3{ 3.0f, 5.0f, 9.0f } });
        track.scales.push_back({ 2.0, math::vector3{ 5.0f, 5.0f, 9.0f } });
        return track;
    }
}

int main()
{
    using namespace assets;
    using namespace assets::animation;

    // ── S1. 키 사이 보간 ──
    const ModelAnimationTrack linear = MakeTrack(0, ModelInterpolationMode::Linear);
    CheckNear(SampleTranslation(linear, 0.0).x, 0.0, 1e-5, "S1 t=0");
    CheckNear(SampleTranslation(linear, 0.5).x, 5.0, 1e-5, "S1 t=0.5 중간");
    CheckNear(SampleTranslation(linear, 1.0).x, 10.0, 1e-5, "S1 t=1 키 위");
    CheckNear(SampleTranslation(linear, 1.25).x, 12.5, 1e-5, "S1 t=1.25 두 번째 구간");
    CheckNear(SampleTranslation(linear, 2.0).x, 20.0, 1e-5, "S1 t=2 마지막 키");

    // ── S2. 첫 키 이전 ──
    // alpha 가 음수가 되어 뒤로 외삽한다(클램프가 아니다).
    CheckNear(SampleTranslation(linear, -1.0).x, -10.0, 1e-5,
        "S2 첫 키 이전은 뒤로 외삽한다");

    // ── S3. 마지막 키 이후 ★ 현상 고정 ──
    // 구간 인덱스가 size-2 에서 멈추므로 마지막 구간의 alpha 가 1을 넘어간다.
    // 클램프였다면 20 이다. S2' 가 커서·이진 탐색으로 바꾸면서 클램프를 넣으면
    // 여기가 빨개진다 — 그때는 의식적으로 골든을 옮기는 것이 맞다.
    CheckNear(SampleTranslation(linear, 3.0).x, 30.0, 1e-5,
        "S3 마지막 키 이후는 클램프가 아니라 외삽한다");

    // ── S4. Step 보간 ──
    const ModelAnimationTrack step = MakeTrack(0, ModelInterpolationMode::Step);
    CheckNear(SampleTranslation(step, 0.999).x, 0.0, 1e-5, "S4 Step 은 계단 유지");
    CheckNear(SampleTranslation(step, 1.0).x, 10.0, 1e-5, "S4 Step 은 키 시각에 올라선다");
    CheckNear(SampleTranslation(step, 1.5).x, 10.0, 1e-5, "S4 Step 은 다음 키까지 유지");
    CheckNear(SampleTranslation(step, 2.5).x, 20.0, 1e-5, "S4 Step 은 마지막 키를 유지");

    // ── S5. 스케일은 x 성분만 읽는다 ★ 현상 고정 ──
    CheckNear(SampleUniformScale(linear, 0.0), 1.0, 1e-5, "S5 t=0 스케일 x");
    CheckNear(SampleUniformScale(linear, 1.0), 3.0, 1e-5, "S5 t=1 스케일 x");
    CheckNear(SampleUniformScale(linear, 0.5), 2.0, 1e-5, "S5 스케일도 보간된다");

    // ── S6. 퇴화 트랙이 죽지 않는다 ──
    ModelAnimationTrack empty{};
    empty.bone = 0;
    CheckNear(SampleTranslation(empty, 1.0).x, 0.0, 1e-5, "S6 빈 트랙은 영벡터");
    CheckNear(SampleUniformScale(empty, 1.0), 1.0, 1e-5, "S6 빈 스케일은 1");

    ModelAnimationTrack single{};
    single.bone = 0;
    single.translations.push_back({ 5.0, math::vector3{ 7.0f, 0.0f, 0.0f } });
    single.scales.push_back({ 5.0, math::vector3{ 4.0f, 1.0f, 1.0f } });
    CheckNear(SampleTranslation(single, 0.0).x, 7.0, 1e-5, "S6 키 하나는 그 값");
    CheckNear(SampleTranslation(single, 99.0).x, 7.0, 1e-5, "S6 키 하나는 시간 무관");
    CheckNear(SampleUniformScale(single, 99.0), 4.0, 1e-5, "S6 스케일 키 하나");

    // ── S7. 채널 테이블 베이크 ──
    // S2' 가 이 표를 프레임마다 다시 만드는 대신 캐시로 바꾼다. 캐시가 무엇을
    // 재현해야 하는지를 여기서 못 박는다.
    ModelAnimationAsset clip{};
    clip.durationTicks = 2.0;
    clip.ticksPerSecond = 1.0;
    clip.tracks.push_back(MakeTrack(2, ModelInterpolationMode::Linear));
    clip.tracks.push_back(MakeTrack(0, ModelInterpolationMode::Linear));
    clip.tracks.push_back(MakeTrack(99, ModelInterpolationMode::Linear)); // 범위 밖

    std::vector<const ModelAnimationTrack*> table;
    BuildTrackTable(clip, 3, table);
    Check(table.size() == 3, "S7 표 길이는 boneCount");
    Check(table[0] != nullptr && table[0]->bone == 0, "S7 bone 0 에 트랙");
    Check(table[1] == nullptr, "S7 트랙 없는 bone 은 null");
    Check(table[2] != nullptr && table[2]->bone == 2, "S7 bone 2 에 트랙");

    // 재사용 시 이전 내용이 남지 않는다(assign 규약) — 캐시로 바꿀 때 실수하기 쉬운 자리.
    ModelAnimationAsset emptyClip{};
    BuildTrackTable(emptyClip, 3, table);
    Check(table.size() == 3 && table[0] == nullptr && table[2] == nullptr,
        "S7 재사용 시 이전 표가 남지 않는다");

    // ── S8. 유니크 키 시각 ──
    // 이벤트 저작의 frameKey 상한이 이 값을 쓴다.
    Check(CountUniqueKeyTimes(clip) == 3, "S8 유니크 키 시각 3");

    // ── S9. 단일 순회 포즈 평가 + 골든 다이제스트 ──
    ModelSkeletonAsset skeleton{};
    skeleton.rootBone = 0;
    skeleton.rootTransform = math::matrix4x4::identity();
    skeleton.globalInverseTransform = math::matrix4x4::identity();
    skeleton.bones.resize(3);
    skeleton.bones[0].name = "root";
    skeleton.bones[0].parent = kInvalidModelAssetIndex;
    skeleton.bones[1].name = "mid";
    skeleton.bones[1].parent = 0;
    skeleton.bones[2].name = "tip";
    skeleton.bones[2].parent = 1;

    Pose pose{};
    EvaluatePose(skeleton, clip, 0.5, pose);
    Check(pose.finals.size() == 3, "S9 포즈 길이는 본 수");
    Check(pose.hasTrack.size() == 3, "S9 hasTrack 길이는 본 수");
    Check(pose.hasTrack[0] == 1 && pose.hasTrack[1] == 0 && pose.hasTrack[2] == 1,
        "S9 채널 유무가 본별로 표시된다");

    // 부모 선행 누적이 실제로 일어나는가.
    //
    // ★ tip 이 10 이 아니라 15 인 것이 맞다. 이 프로브를 처음 쓸 때 10 으로
    //   적었다가 여기서 잡혔다 — 부모의 **스케일이 자식의 오프셋에 곱해진다**.
    //   t=0.5 에서 각 로컬은 scale 2 · translation 5 이고(스케일도 키에서
    //   보간된다, S5), row-vector S*R*T 규약에서 합성 이동은
    //   t_child * S_parent + t_parent = 5*2 + 5 = 15 이다. bone 1 은 채널이
    //   없어 부모 전역을 그대로 잇는다(위 hasTrack 단정).
    //
    //   이 숫자가 곧 "누적이 실제로 일어난다"의 증거다. 부모를 무시하는
    //   구현이면 5 가, 스케일을 빠뜨리면 10 이 나온다 — 둘 다 여기서 갈린다.
    const float tipX = pose.finals[2].m[3][0];
    const float rootX = pose.finals[0].m[3][0];
    CheckNear(rootX, 5.0, 1e-4, "S9 root 는 t=0.5 에서 5");
    CheckNear(tipX, 15.0, 1e-4, "S9 tip 은 부모의 스케일과 이동을 함께 물려받는다");

    const std::uint32_t digest = DigestMatrices(pose.finals);
    std::printf("[POSE CONTRACT] poseDigest=%08X checks=%d\n", digest, g_checks);

    // ★ 골든(2026-09-15 확정). 이 값이 바뀌었다면 포즈 산술이 바뀐 것이다 —
    //   S2'·S3.5 에서는 정상이고, 그 밖의 변경에서는 회귀다.
    //
    //   Debug 와 Release 가 **같은 값**을 낸다(둘 다 BCD34505). 부동소수점
    //   결과가 최적화 수준에 의존하지 않는다는 뜻이고, 그래서 이 골든을 구성
    //   하나에만 박지 않고 양쪽에서 같은 상수로 요구한다.
    constexpr std::uint32_t kExpectedDigest = 0xBCD34505u;
    Check(digest == kExpectedDigest, "S9 포즈 다이제스트 골든");

    std::printf("[POSE CONTRACT] checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
