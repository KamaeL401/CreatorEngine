#pragma once

#include <cstdint>

namespace material_graph
{
    struct ScenePrimitiveCacheContract final
    {
        static constexpr std::uint32_t kCapacity = 16384;
        static constexpr std::uint32_t kProbeCount = 8;
        // 정점당 position/uv, normal, tangent, bitangent와 이전 object x/y(64), raster clip(16).
        // 이전 object z 세 개는 삼각형 공용 float4(16)에 둔다. 읽지 않는 w/uvLod.zw만
        // 버리고 양자화하지 않아 기존 복원/temporal 계산의 입력 정밀도를 유지한다.
        static constexpr std::uint32_t kVertexBytes = 80;
        static constexpr std::uint32_t kTriangleBytes = 3 * kVertexBytes + 16;
        static_assert(kTriangleBytes == 256);
        static constexpr std::uint64_t kKeyBytes = std::uint64_t{kCapacity} * sizeof(std::uint32_t);
        static constexpr std::uint64_t kDataBytes = std::uint64_t{kCapacity} * kTriangleBytes;
        static_assert((kCapacity & (kCapacity - 1)) == 0);
    };
} // namespace material_graph
