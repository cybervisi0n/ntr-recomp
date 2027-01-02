#include <simulator/sim_g3_GlobalState.hpp>

extern "C" void ntr_begin_triangles(void)
{
    // libntr checks all four W values even when submitting three vertices.
    // An unused zero W discards every triangle until the first quad.
    SIM::G3::FixedPointVertex unused{};
    unused.w = 1;
    SIM::G3::GetGlobalState().SetPolygonVertex(3, unused);
}

#ifdef NTR_WRAP_GRAPHICS
using SIM::G3::FixedPointVertex;
using SIM::G3::GlobalState;

extern "C" void __real__ZN3SIM2G311GlobalState13SubmitPolygonEi(GlobalState *, int);

static FixedPointVertex intersection(const FixedPointVertex& a, const FixedPointVertex& b, double t)
{
    FixedPointVertex v{};
    for (int i = 0; i < 4; ++i)
        v.nums[i] = (fx32)(a.nums[i] * (1 - t) + b.nums[i] * t);
    for (auto field : {&FixedPointVertex::normalX, &FixedPointVertex::normalY,
                       &FixedPointVertex::normalZ, &FixedPointVertex::s, &FixedPointVertex::t,
                       &FixedPointVertex::r, &FixedPointVertex::g, &FixedPointVertex::b,
                       &FixedPointVertex::a})
        v.*field = a.*field + (b.*field - a.*field) * t;
    return v;
}

// libntr masks W to 24 bits before dividing. Clip primitives crossing the
// near plane in homogeneous coordinates while signed W is still available.
extern "C" void __wrap__ZN3SIM2G311GlobalState13SubmitPolygonEi(GlobalState *state, int count)
{
    if (count != 3 && count != 4)
        return;
    FixedPointVertex original[4], buffers[2][16];
    auto *in = buffers[0], *out = buffers[1];
    bool clip = false;
    for (int i = 0; i < 4; ++i) {
        original[i] = in[i] = state->GetPolygonVertex(i);
        if (i < count && (in[i].w <= 0 || in[i].z < -(long long)in[i].w))
            clip = true;
    }
    if (!clip)
        return __real__ZN3SIM2G311GlobalState13SubmitPolygonEi(state, count);

    for (int plane = 0; plane < 6; ++plane) {
        auto distance = [plane](const FixedPointVertex& v) {
            double axis = v.nums[plane / 2];
            return v.w + (plane & 1 ? -axis : axis);
        };
        int n = 0;
        // A non-convex guest primitive can cross a plane more than twice.
        for (int i = 0; i < count; ++i) {
            if (n > 14)
                return;
            const auto& a = in[i];
            const auto& b = in[(i + 1) % count];
            double da = distance(a), db = distance(b);
            if (da >= 0)
                out[n++] = a;
            if ((da < 0 && db > 0) || (da > 0 && db < 0))
                out[n++] = intersection(a, b, da / (da - db));
        }
        if (n < 3)
            return;
        count = n;
        auto *tmp = in;
        in = out;
        out = tmp;
    }
    ntr_begin_triangles();
    for (int i = 2; i < count; ++i) {
        state->SetPolygonVertex(0, in[0]);
        state->SetPolygonVertex(1, in[i - 1]);
        state->SetPolygonVertex(2, in[i]);
        __real__ZN3SIM2G311GlobalState13SubmitPolygonEi(state, 3);
    }
    // Triangle and quad strips reuse the original vertices.
    for (int i = 0; i < 4; ++i)
        state->SetPolygonVertex(i, original[i]);
}
#endif
