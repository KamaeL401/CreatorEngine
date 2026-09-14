#pragma once
#include <flowpool/flowpool.hpp>

// 엔진의 CPU 실행 계층. 프레임 경로마다 전용 스레드 풀을 세우는 대신 프로세스에
// 둘을 둔다 — 하나는 프레임 계산, 하나는 커널에서 막히는 일.
//
// 채택 여부·측정 결과·남은 한계는 ThirdParty/FlowPool/PROVENANCE.md에 있다.
namespace Engine
{
    // 프레임 안에서 완결하는 범위 계산. 폭은 논리 프로세서 수다.
    //
    // 일부러 파괴하지 않는다 — 종료 시 정적 소멸 순서와 워커 스레드는 서로를
    // 기다려 주지 않고, 프레임이 도는 중에 arena를 내리는 것은 정의되지 않은
    // 동작이다. oneTBB는 프로세스가 끝날 때 자기 스레드를 정리한다.
    flowpool::runtime& CpuRuntime();

    // 커널에서 막히는 일 — 파일 읽기, 셰이더 컴파일. 막힌 워커는 아무도 훔쳐갈 수
    // 없는 슬롯을 붙들고 있으므로, 계산용 폭 바깥에 자리를 따로 얻는다.
    //
    // 프레임 범위를 여기에 내지 않는다. 반대도 마찬가지다.
    flowpool::runtime& IoRuntime();
} // namespace Engine
