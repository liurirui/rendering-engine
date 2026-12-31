#pragma once

#include <Base/Constants.h>
#include <cstdint>

NAMESPACE_START
namespace builtin_shader {

// 由 shader_contract_tests 生成，更新前须核对绑定布局和绘制快路径。
inline constexpr std::uint64_t litVertex = 0x37248925106862b2ull;
inline constexpr std::uint64_t litFragment = 0x1cc4a468c68cbc7dull;
inline constexpr std::uint64_t depthVertex = 0xf79b887b0bbb26f7ull;
inline constexpr std::uint64_t deformedDepthVertex = 0x11723ac0c17989d0ull;
inline constexpr std::uint64_t depthFragment = 0x9e2ed745f3d4de7eull;
inline constexpr std::uint64_t clusterStorage = 0xfc88255663aa225aull;
inline constexpr std::uint64_t fogStorage = 0x94805f4ee530eeeaull;

}
NAMESPACE_END
