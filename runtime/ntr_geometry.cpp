#include <simulator/sim_g3_GlobalState.hpp>

extern "C" void ntr_begin_triangles(void)
{
    // libntr checks all four W values even when submitting three vertices.
    // An unused zero W discards every triangle until the first quad.
    SIM::G3::FixedPointVertex unused{};
    unused.w = 1;
    SIM::G3::GetGlobalState().SetPolygonVertex(3, unused);
}
