#include "ModelDeformation.h"
#include "MeshResource.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

NAMESPACE_START

namespace {
// 共用单位 2^-149 / 65535，精确表示 binary32、UNorm8 和 UNorm16。
// 277 位覆盖 binary32 量程，16 位留给公分母，再为数组求和和量化留出进位。
struct ExactWeight {
    static constexpr std::size_t wordCount = (277 + 16 + std::numeric_limits<std::size_t>::digits + 8 + 31) / 32;
    std::array<std::uint32_t, wordCount> words{};

    static ExactWeight from(const JointInfluence& influence) {
        constexpr auto commonDenominator = 65535u;
        if (influence.encoding != JointWeightEncoding::Float) {
            const auto factor = influence.encoding == JointWeightEncoding::UNorm8 ? commonDenominator / 255u : 1u;
            return fromMantissa(static_cast<std::uint32_t>(influence.weight) * factor, 149);
        }
        return fromFloat(influence.weight).scaled(commonDenominator);
    }

    static ExactWeight fromFloat(float value) {
        static_assert(sizeof(float) == sizeof(std::uint32_t) && std::numeric_limits<float>::is_iec559 &&
            std::numeric_limits<float>::digits == 24, "Skin quantization requires binary32 weights");
        std::uint32_t bits;
        std::memcpy(&bits, &value, sizeof(bits));
        const auto exponent = (bits >> 23) & 255u;
        const auto mantissa = (bits & 0x7fffffu) | (exponent ? 0x800000u : 0u);
        return fromMantissa(mantissa, exponent ? exponent - 1 : 0);
    }

    static ExactWeight fromMantissa(std::uint32_t mantissa, unsigned shift) {
        const auto index = shift / 32;
        const auto shifted = std::uint64_t(mantissa) << (shift % 32);
        ExactWeight result;
        result.words[index] = static_cast<std::uint32_t>(shifted);
        result.words[index + 1] = static_cast<std::uint32_t>(shifted >> 32);
        return result;
    }

    ExactWeight& operator+=(const ExactWeight& other) {
        std::uint64_t carry = 0;
        for (std::size_t i = 0; i < words.size(); ++i) {
            const auto sum = std::uint64_t(words[i]) + other.words[i] + carry;
            words[i] = static_cast<std::uint32_t>(sum);
            carry = sum >> 32;
        }
        return *this;
    }

    ExactWeight scaled(unsigned factor) const {
        ExactWeight result;
        std::uint64_t carry = 0;
        for (std::size_t i = 0; i < words.size(); ++i) {
            const auto product = std::uint64_t(words[i]) * factor + carry;
            result.words[i] = static_cast<std::uint32_t>(product);
            carry = product >> 32;
        }
        return result;
    }

    // 调用方保证 minuend >= subtrahend。
    friend ExactWeight operator-(ExactWeight minuend, const ExactWeight& subtrahend) {
        constexpr auto base = std::uint64_t{1} << 32;
        std::uint64_t borrow = 0;
        for (std::size_t i = 0; i < minuend.words.size(); ++i) {
            const auto difference = base + minuend.words[i] - subtrahend.words[i] - borrow;
            minuend.words[i] = static_cast<std::uint32_t>(difference);
            borrow = 1 - (difference >> 32);
        }
        return minuend;
    }

    friend bool operator<(const ExactWeight& a, const ExactWeight& b) {
        return std::lexicographical_compare(a.words.rbegin(), a.words.rend(), b.words.rbegin(), b.words.rend());
    }
};

struct RankedInfluence {
    std::size_t joint = 0;
    ExactWeight weight;
};

bool validWeight(const JointInfluence& influence) {
    const auto value = influence.weight;
    if (!std::isfinite(value) || value <= 0.f) return false;
    if (influence.encoding == JointWeightEncoding::Float) return true;
    const auto limit = influence.encoding == JointWeightEncoding::UNorm8 ? 255.f : 65535.f;
    return value <= limit && std::floor(value) == value;
}
}

void packJointInfluences(MeshVertex& vertex, std::vector<JointInfluence>& influences, std::size_t jointCount) {
    vertex.joints.fill(0);
    vertex.weights.fill(0);
    influences.erase(std::remove_if(influences.begin(), influences.end(), [&](const auto& influence) {
        return influence.joint >= jointCount || influence.joint > (std::numeric_limits<std::uint16_t>::max)() ||
            !validWeight(influence);
    }), influences.end());
    std::sort(influences.begin(), influences.end(), [](const auto& a, const auto& b) { return a.joint < b.joint; });

    // 末尾保留一个候选槽，每次合并一组同关节影响后只留下最强的四项。
    std::array<RankedInfluence, 5> strongest;
    std::size_t count = 0;
    for (auto cursor = influences.begin(); cursor != influences.end();) {
        RankedInfluence entry;
        entry.joint = cursor->joint;
        do {
            entry.weight += ExactWeight::from(*cursor);
            ++cursor;
        } while (cursor != influences.end() && cursor->joint == entry.joint);
        strongest[count] = entry;
        std::sort(strongest.begin(), strongest.begin() + count + 1, [](const auto& a, const auto& b) {
            if (a.weight.words == b.weight.words) return a.joint < b.joint;
            return b.weight < a.weight;
        });
        count = (std::min)(count + 1, vertex.weights.size());
    }
    if (count == 0) return;
    if (count == 1) {
        vertex.joints[0] = static_cast<std::uint16_t>(strongest[0].joint);
        vertex.weights[0] = 255;
        return;
    }

    ExactWeight total;
    for (std::size_t i = 0; i < count; ++i) total += strongest[i].weight;
    struct Fraction {
        ExactWeight numerator;
        std::size_t slot = 0;
    };
    std::array<Fraction, 4> fractions;
    unsigned missing = 255;
    for (std::size_t i = 0; i < count; ++i) {
        const auto& influence = strongest[i];
        const auto numerator = influence.weight.scaled(255);
        // 整数二分求商的下界。余量共用同一分母，可以直接比较分子。
        unsigned integral = 0;
        for (unsigned step = 128; step != 0; step /= 2) {
            if (!(numerator < total.scaled(integral + step))) integral += step;
        }
        missing -= integral;
        vertex.joints[i] = static_cast<std::uint16_t>(influence.joint);
        vertex.weights[i] = static_cast<std::uint8_t>(integral);
        fractions[i] = {numerator - total.scaled(integral), i};
    }
    std::sort(fractions.begin(), fractions.begin() + count, [&](const auto& a, const auto& b) {
        if (a.numerator.words == b.numerator.words) return vertex.joints[a.slot] < vertex.joints[b.slot];
        return b.numerator < a.numerator;
    });
    for (unsigned i = 0; i < missing; ++i) ++vertex.weights[fractions[i].slot];
}

NAMESPACE_END
