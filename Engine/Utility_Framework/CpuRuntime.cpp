#include "CpuRuntime.h"

#include <cstdlib>

namespace Engine
{
    namespace
    {
        // 진단용 손잡이다. 기본은 자동(논리 프로세서 수)이고, 프레임 예산을 재는
        // 동안 arena 폭만 바꿔 보려고 환경 변수로만 덮는다. 제품 경로는 이 변수를
        // 설정하지 않으며, 값이 없거나 양수가 아니면 자동으로 돌아간다.
        int ResolveConcurrency()
        {
            std::size_t length = 0;
            char buffer[16]{};
            if (0 != getenv_s(&length, buffer, sizeof(buffer), "CREATOR_CPU_CONCURRENCY"))
            {
                return 0;
            }
            if (0 == length)
            {
                return 0;
            }
            const int requested = std::atoi(buffer);
            return requested > 0 ? requested : 0;
        }

        // I/O는 코어 수가 아니라 동시에 기다릴 수 있는 요청 수로 정한다. 막혀 있는
        // 동안 CPU를 쓰지 않으므로 코어보다 많아도 된다. 옛 WorkerPool이 논리
        // 프로세서 수만큼, 죽은 AssetLoadJob이 16을 세웠다 — 그 사이를 잡는다.
        constexpr int kIoConcurrency = 12;
    } // namespace

    flowpool::runtime& CpuRuntime()
    {
        // 우선순위는 기본값으로 둔다. THREAD_PRIORITY_HIGHEST로 올려 본 측정에서
        // 폭 6·8·12 전부 더 느려졌다 — 이 엔진에는 이미 최고 우선순위 스레드가
        // 수십 개 있어서 arena 워커를 올리면 렌더·제출 스레드를 더 밀어낸다.
        static flowpool::runtime* instance =
            new flowpool::runtime({.concurrency = ResolveConcurrency()});
        return *instance;
    }

    flowpool::runtime& IoRuntime()
    {
        static flowpool::runtime* instance = new flowpool::runtime(
            {.concurrency = kIoConcurrency, .may_block = true});
        return *instance;
    }
} // namespace Engine
