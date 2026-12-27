#pragma once
// Four floats worked out side by side: the same operations in the same order as one at a time, so every bit is the same (the
// build does not let the compiler contract them). Plain loops where the compiler has no vectors of its own.

#include <cstring>

namespace mhf::psp {

#if defined(__clang__) || defined(__GNUC__)
typedef float Lanes4 __attribute__((vector_size(16)));
#else
struct Lanes4 {
    float v[4];
    float &operator[](int i) { return v[i]; }
    float operator[](int i) const { return v[i]; }
};
#define MHF_LANES4_OP(op)                                  \
    inline Lanes4 operator op(Lanes4 a, const Lanes4 &b) { \
        for (int i = 0; i < 4; ++i) a.v[i] = a.v[i] op b.v[i]; \
        return a;                                          \
    }                                                      \
    inline Lanes4 operator op(Lanes4 a, float b) {         \
        for (int i = 0; i < 4; ++i) a.v[i] = a.v[i] op b;  \
        return a;                                          \
    }
MHF_LANES4_OP(+)
MHF_LANES4_OP(-)
MHF_LANES4_OP(*)
#undef MHF_LANES4_OP
#endif

[[nodiscard]] inline Lanes4 lanes4(float a, float b, float c, float d) { return Lanes4{a, b, c, d}; }
[[nodiscard]] inline Lanes4 load4(const float *from) {
    Lanes4 r;
    std::memcpy(&r, from, sizeof r);
    return r;
}

// A matrix by its columns (four rows each), read once for many points.
struct Columns4 {
    Lanes4 c[4];
    Columns4() = default;
    explicit Columns4(const float *m) : c{load4(m), load4(m + 4), load4(m + 8), load4(m + 12)} {}
    [[nodiscard]] Lanes4 at(float x, float y, float z) const { return c[0] * x + c[1] * y + c[2] * z + c[3]; }
};

} // namespace mhf::psp
