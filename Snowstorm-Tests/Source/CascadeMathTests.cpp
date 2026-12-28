#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <glm/gtc/matrix_transform.hpp>

#include "Snowstorm/Render/CascadeMath.hpp"

using namespace Snowstorm;
using Catch::Approx;

namespace
{
	constexpr float kNear = 0.5f;
	constexpr float kFar = 200.0f;

	glm::mat4 CameraViewProj(const glm::vec3& pos, float yaw = 0.0f)
	{
		const glm::mat4 proj = glm::perspectiveRH_ZO(glm::radians(60.0f), 16.0f / 9.0f, kNear, kFar);
		const glm::mat4 view = glm::rotate(glm::mat4(1.0f), -yaw, glm::vec3(0, 1, 0)) * glm::translate(glm::mat4(1.0f), -pos);
		return proj * view;
	}

	const glm::vec3 kSun = glm::normalize(glm::vec3(0.3f, -1.0f, 0.2f));
}

TEST_CASE("cascade splits: endpoints and monotonic", "[cascade]")
{
	const auto s = CascadeMath::ComputeSplits(kNear, 150.0f, 4, 0.8f);
	REQUIRE(s[3] == Approx(150.0f));
	REQUIRE(s[0] > kNear);
	for (uint32_t i = 1; i < 4; ++i)
	{
		REQUIRE(s[i] > s[i - 1]);
	}
}

TEST_CASE("cascade splits: lambda 0 is uniform, lambda 1 is logarithmic", "[cascade]")
{
	const auto uni = CascadeMath::ComputeSplits(1.0f, 101.0f, 4, 0.0f);
	REQUIRE(uni[0] == Approx(26.0f));
	REQUIRE(uni[1] == Approx(51.0f));
	const auto lg = CascadeMath::ComputeSplits(1.0f, 10000.0f, 4, 1.0f);
	REQUIRE(lg[0] == Approx(10.0f));
	REQUIRE(lg[1] == Approx(100.0f));
}

TEST_CASE("cascade splits: a single cascade covers the whole range", "[cascade]")
{
	const auto s = CascadeMath::ComputeSplits(kNear, 80.0f, 1, 0.8f);
	REQUIRE(s[0] == Approx(80.0f));
}

TEST_CASE("slice corners sit at the requested view depths", "[cascade]")
{
	const glm::mat4 vp = CameraViewProj(glm::vec3(0.0f));
	const auto c = CascadeMath::SliceCorners(glm::inverse(vp), kNear, kFar, 10.0f, 40.0f);
	for (int i = 0; i < 4; ++i)
	{
		REQUIRE(-c[i].z == Approx(10.0f).margin(1e-3f));
		REQUIRE(-c[i + 4].z == Approx(40.0f).margin(1e-3f));
	}
}

TEST_CASE("fit sphere contains every slice corner", "[cascade]")
{
	const glm::mat4 vp = CameraViewProj(glm::vec3(3.0f, 2.0f, -5.0f), 0.7f);
	const auto c = CascadeMath::SliceCorners(glm::inverse(vp), kNear, kFar, 5.0f, 60.0f);
	const auto s = CascadeMath::FitSphere(c);
	for (const glm::vec3& p : c)
	{
		REQUIRE(glm::length(p - s.Center) <= s.Radius + 1e-4f);
	}
}

TEST_CASE("fit sphere radius is invariant under camera rotation", "[cascade]")
{
	const auto a = CascadeMath::FitSphere(
	    CascadeMath::SliceCorners(glm::inverse(CameraViewProj(glm::vec3(0.0f), 0.0f)), kNear, kFar, 5.0f, 60.0f));
	const auto b = CascadeMath::FitSphere(
	    CascadeMath::SliceCorners(glm::inverse(CameraViewProj(glm::vec3(0.0f), 1.9f)), kNear, kFar, 5.0f, 60.0f));
	REQUIRE(a.Radius == Approx(b.Radius).margin(0.07f));
}

TEST_CASE("cascade matrix is unchanged by sub-texel translation of the slice centre", "[cascade]")
{
	constexpr uint32_t res = 2048;
	CascadeMath::Sphere s{glm::vec3(10.0f, 4.0f, -3.0f), 25.0f};
	const float texel = CascadeMath::TexelWorldSize(s.Radius, res);

	const glm::mat4 base = CascadeMath::CascadeViewProj(s, kSun, res, 50.0f);
	CascadeMath::Sphere moved = s;
	// Small shift along the light-space X axis: well under half a texel.
	const glm::vec3 right = glm::normalize(glm::cross(kSun, glm::vec3(0, 1, 0)));
	moved.Center += right * (0.2f * texel);
	const glm::mat4 snappedSame = CascadeMath::CascadeViewProj(moved, kSun, res, 50.0f);
	for (int c = 0; c < 4; ++c)
	{
		for (int r = 0; r < 4; ++r)
		{
			REQUIRE(snappedSame[c][r] == Approx(base[c][r]).margin(1e-5f));
		}
	}
}

TEST_CASE("cascade matrix moves in whole texels", "[cascade]")
{
	constexpr uint32_t res = 1024;
	CascadeMath::Sphere s{glm::vec3(1.3f, 0.7f, 2.9f), 12.0f};
	const glm::mat4 vp = CascadeMath::CascadeViewProj(s, kSun, res, 0.0f);
	// The sphere centre projects to within half a texel of NDC origin (snap residual).
	const glm::vec4 ndc = vp * glm::vec4(s.Center, 1.0f);
	const float halfTexelNdc = 1.0f / static_cast<float>(res);
	REQUIRE(std::abs(ndc.x) <= halfTexelNdc + 1e-5f);
	REQUIRE(std::abs(ndc.y) <= halfTexelNdc + 1e-5f);
}

TEST_CASE("every slice corner projects inside the cascade NDC box", "[cascade]")
{
	constexpr uint32_t res = 2048;
	const glm::mat4 vp = CameraViewProj(glm::vec3(-4.0f, 1.5f, 8.0f), 2.3f);
	const auto c = CascadeMath::SliceCorners(glm::inverse(vp), kNear, kFar, 20.0f, 90.0f);
	const auto s = CascadeMath::FitSphere(c);
	const glm::mat4 lvp = CascadeMath::CascadeViewProj(s, kSun, res, 30.0f);
	// Snapping moves the box by up to half a texel, so allow a one-texel margin.
	const float margin = 1.0f + 2.0f / static_cast<float>(res);
	for (const glm::vec3& p : c)
	{
		const glm::vec4 n = lvp * glm::vec4(p, 1.0f);
		REQUIRE(std::abs(n.x) <= margin);
		REQUIRE(std::abs(n.y) <= margin);
		REQUIRE(n.z >= -1e-4f);
		REQUIRE(n.z <= 1.0f + 1e-4f);
	}
}

TEST_CASE("ComputeFit returns contiguous cascades with a matrix per slice", "[cascade]")
{
	const glm::mat4 vp = CameraViewProj(glm::vec3(2.0f, 1.0f, -3.0f), 0.4f);
	const auto fit = CascadeMath::ComputeFit(glm::inverse(vp), kNear, kFar, kSun, 3, 0.7f, 1024, 20.0f);
	REQUIRE(fit.Count == 3);
	REQUIRE(fit.Splits[2] == Approx(kFar));
	for (uint32_t i = 0; i < fit.Count; ++i)
	{
		REQUIRE(fit.Radius[i] > 0.0f);
		if (i > 0)
		{
			REQUIRE(fit.Splits[i] > fit.Splits[i - 1]);
			REQUIRE(fit.Radius[i] > fit.Radius[i - 1]);
		}
	}
	const auto one = CascadeMath::ComputeFit(glm::inverse(vp), kNear, kFar, kSun, 9, 0.7f, 1024, 20.0f);
	REQUIRE(one.Count == CascadeMath::kMaxCascades);
}

TEST_CASE("Cascade atlas tiles are disjoint, in bounds, and match their UV rects", "[cascade]")
{
	constexpr uint32_t kTile = 1024;
	constexpr uint32_t kAtlas = kTile * CascadeMath::kCascadeAtlasCols;
	constexpr auto kAtlasF = static_cast<float>(kAtlas);
	static_assert(CascadeMath::kCascadeAtlasCols * CascadeMath::kCascadeAtlasCols >= CascadeMath::kMaxCascades);
	for (uint32_t i = 0; i < CascadeMath::kMaxCascades; ++i)
	{
		const auto t = CascadeMath::AtlasTile(i, kTile);
		REQUIRE(t.Size == kTile);
		REQUIRE(t.X + t.Size <= kAtlas);
		REQUIRE(t.Y + t.Size <= kAtlas);

		const glm::vec4 uv = CascadeMath::AtlasUvRect(i);
		REQUIRE(uv.x == Approx(static_cast<float>(t.X) / kAtlasF));
		REQUIRE(uv.y == Approx(static_cast<float>(t.Y) / kAtlasF));
		REQUIRE(uv.z == Approx(static_cast<float>(t.Size) / kAtlasF));
		REQUIRE(uv.w == Approx(static_cast<float>(t.Size) / kAtlasF));

		for (uint32_t j = i + 1; j < CascadeMath::kMaxCascades; ++j)
		{
			const auto o = CascadeMath::AtlasTile(j, kTile);
			REQUIRE((t.X != o.X || t.Y != o.Y));
		}
	}
}

TEST_CASE("Cascade bias scale is the radius ratio against cascade 0", "[cascade]")
{
	const auto vp = CameraViewProj({0, 2, 0});
	const auto fit = CascadeMath::ComputeFit(glm::inverse(vp), kNear, kFar, kSun, 4, 0.7f, 1024, 20.0f);
	REQUIRE(CascadeMath::BiasScale(fit.Radius[0], fit.Radius[0]) == Approx(1.0f));
	for (uint32_t i = 1; i < fit.Count; ++i)
	{
		REQUIRE(CascadeMath::BiasScale(fit.Radius[i], fit.Radius[0]) > 1.0f);
	}
	REQUIRE(CascadeMath::BiasScale(5.0f, 0.0f) == Approx(1.0f));
}

TEST_CASE("cascade shading block: matrices, rects and bias scales follow the fit", "[cascade]")
{
	const CascadeMath::CascadeFit fit = CascadeMath::ComputeFit(glm::inverse(CameraViewProj({0, 5, 0})), kNear, 100.0f,
	                                                            kSun, 3, 0.7f, 1024, 25.0f);
	const CascadeMath::ShadingBlock b = CascadeMath::MakeShading(fit);
	REQUIRE(b.Count == 3);
	for (uint32_t i = 0; i < 3; ++i)
	{
		REQUIRE(b.ViewProj[i] == fit.ViewProj[i]);
		REQUIRE(b.Splits[static_cast<int>(i)] == Approx(fit.Splits[i]));
		REQUIRE(b.AtlasRect[i] == CascadeMath::AtlasUvRect(i));
	}
	REQUIRE(b.BiasScale.x == Approx(1.0f));
	REQUIRE(b.BiasScale.y > 1.0f);
	REQUIRE(b.BiasScale.z > b.BiasScale.y);
	REQUIRE(b.BiasScale.w == Approx(1.0f));
	REQUIRE(b.ViewProj[3] == glm::mat4(1.0f));
}

TEST_CASE("cascade selection: first split covering the depth, count past the last", "[cascade]")
{
	const glm::vec4 splits(10.0f, 30.0f, 80.0f, 80.0f);
	REQUIRE(CascadeMath::SelectCascade(splits, 3, 1.0f) == 0);
	REQUIRE(CascadeMath::SelectCascade(splits, 3, 10.0f) == 1);
	REQUIRE(CascadeMath::SelectCascade(splits, 3, 79.9f) == 2);
	REQUIRE(CascadeMath::SelectCascade(splits, 3, 80.0f) == 3);
	REQUIRE(CascadeMath::SelectCascade(splits, 0, 1.0f) == 0);
}

namespace
{
	// Sun straight down on a slice of radius 10 at the origin: the volume is x,z in [-10, 10], and y from
	// -10 (far side) to 10 + pullback 5 (near plane, toward the sun).
	Frustum DownwardCascade()
	{
		return Frustum::FromViewProjection(
		    CascadeMath::CascadeViewProj({glm::vec3(0.0f), 10.0f}, glm::vec3(0.0f, -1.0f, 0.0f), 1024, 5.0f));
	}

	AABB UnitBoxAt(const glm::vec3& c)
	{
		return {c - glm::vec3(1.0f), c + glm::vec3(1.0f)};
	}
}

TEST_CASE("cascade cull: a box inside or straddling the volume casts", "[cascade]")
{
	const Frustum f = DownwardCascade();
	REQUIRE(CascadeMath::CastsIntoCascade(f, UnitBoxAt(glm::vec3(0.0f))));
	REQUIRE(CascadeMath::CastsIntoCascade(f, UnitBoxAt(glm::vec3(10.5f, 0.0f, 0.0f))));
	REQUIRE(CascadeMath::CastsIntoCascade(f, {glm::vec3(-100.0f), glm::vec3(100.0f)}));
}

TEST_CASE("cascade cull: a box outside sideways is dropped", "[cascade]")
{
	const Frustum f = DownwardCascade();
	for (const glm::vec3 c : {glm::vec3(13.0f, 0.0f, 0.0f), glm::vec3(-13.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, 13.0f),
	                          glm::vec3(0.0f, 0.0f, -13.0f)})
	{
		REQUIRE_FALSE(CascadeMath::CastsIntoCascade(f, UnitBoxAt(c)));
	}
}

TEST_CASE("cascade cull: a box toward the light is kept only within the pullback", "[cascade]")
{
	const Frustum f = DownwardCascade();
	REQUIRE(CascadeMath::CastsIntoCascade(f, UnitBoxAt(glm::vec3(0.0f, 13.0f, 0.0f))));
	REQUIRE_FALSE(CascadeMath::CastsIntoCascade(f, UnitBoxAt(glm::vec3(0.0f, 500.0f, 0.0f))));
}

TEST_CASE("cascade cull: a box beyond the far side is dropped", "[cascade]")
{
	REQUIRE_FALSE(CascadeMath::CastsIntoCascade(DownwardCascade(), UnitBoxAt(glm::vec3(0.0f, -13.0f, 0.0f))));
}

TEST_CASE("cascade cull: a box without computed bounds is kept", "[cascade]")
{
	REQUIRE(CascadeMath::CastsIntoCascade(DownwardCascade(), {glm::vec3(0.0f), glm::vec3(0.0f)}));
}

TEST_CASE("cascade blend: no band and no fade leaves hard selection", "[cascade]")
{
	const auto inv = glm::inverse(CameraViewProj({0, 5, 0}));
	const CascadeMath::CascadeFit fit = CascadeMath::ComputeFit(inv, kNear, 100.0f, kSun, 4, 0.7f, 1024, 25.0f);
	const CascadeMath::ShadingBlock b = CascadeMath::MakeShading(fit);
	for (float d = kNear; d < 110.0f; d += 0.25f)
	{
		const CascadeMath::SampleWeights w = CascadeMath::ComputeSampleWeights(b, d);
		REQUIRE(w.Cascade == CascadeMath::SelectCascade(b.Splits, b.Count, d));
		REQUIRE(w.Blend == 0.0f);
		REQUIRE(w.Fade == 0.0f);
	}
}

TEST_CASE("cascade blend: the weight ramps to the next cascade across each boundary", "[cascade]")
{
	const auto inv = glm::inverse(CameraViewProj({0, 5, 0}));
	const CascadeMath::CascadeFit fit =
	    CascadeMath::ComputeFit(inv, kNear, 100.0f, kSun, 3, 0.7f, 1024, 25.0f, 0.2f);
	const CascadeMath::ShadingBlock b = CascadeMath::MakeShading(fit);
	float sliceNear = kNear;
	for (uint32_t i = 0; i + 1 < fit.Count; ++i)
	{
		const float start = b.BlendStart[static_cast<int>(i)];
		const float split = fit.Splits[i];
		REQUIRE(start == Approx(split - 0.2f * (split - sliceNear)));
		REQUIRE(CascadeMath::ComputeSampleWeights(b, start).Blend == 0.0f);
		const auto mid = CascadeMath::ComputeSampleWeights(b, 0.5f * (start + split));
		REQUIRE(mid.Cascade == i);
		REQUIRE(mid.Blend == Approx(0.5f));
		const auto end = CascadeMath::ComputeSampleWeights(b, split - 1e-3f);
		REQUIRE(end.Blend == Approx(1.0f).margin(0.01f));
		const auto after = CascadeMath::ComputeSampleWeights(b, split);
		REQUIRE(after.Cascade == i + 1);
		REQUIRE(after.Blend == 0.0f);
		sliceNear = split;
	}
	// The last cascade has nothing to blend into.
	REQUIRE(CascadeMath::ComputeSampleWeights(b, 99.9f).Blend == 0.0f);
}

TEST_CASE("cascade blend: the next cascade's map covers the whole band", "[cascade]")
{
	const auto inv = glm::inverse(CameraViewProj({0, 5, 0}));
	const CascadeMath::CascadeFit fit =
	    CascadeMath::ComputeFit(inv, kNear, 100.0f, kSun, 4, 0.7f, 1024, 25.0f, 0.3f);
	for (uint32_t i = 0; i + 1 < fit.Count; ++i)
	{
		for (const glm::vec3& p :
		     CascadeMath::SliceCorners(inv, kNear, 100.0f, fit.BlendStart[i], fit.Splits[i]))
		{
			const glm::vec4 clip = fit.ViewProj[i + 1] * glm::vec4(p, 1.0f);
			REQUIRE(std::abs(clip.x) <= 1.001f);
			REQUIRE(std::abs(clip.y) <= 1.001f);
		}
	}
}

TEST_CASE("cascade fade: ramps from unchanged to unshadowed at the last split", "[cascade]")
{
	const auto inv = glm::inverse(CameraViewProj({0, 5, 0}));
	const CascadeMath::CascadeFit fit = CascadeMath::ComputeFit(inv, kNear, 100.0f, kSun, 4, 0.7f, 1024, 25.0f);
	const CascadeMath::ShadingBlock b = CascadeMath::MakeShading(fit, 0.1f);
	const float start = 100.0f - 0.1f * (100.0f - kNear);
	REQUIRE(b.FadeStart == Approx(start));
	REQUIRE(CascadeMath::ComputeSampleWeights(b, start - 1.0f).Fade == 0.0f);
	REQUIRE(CascadeMath::ComputeSampleWeights(b, 0.5f * (start + 100.0f)).Fade == Approx(0.5f));
	REQUIRE(CascadeMath::ComputeSampleWeights(b, 99.999f).Fade == Approx(1.0f).margin(0.01f));
	REQUIRE(CascadeMath::ComputeSampleWeights(b, 100.0f).Cascade == fit.Count);
}

TEST_CASE("cascade shadow distance: ends the splits, capped at the far plane", "[cascade]")
{
	const auto inv = glm::inverse(CameraViewProj({0, 5, 0}));
	const auto fit = [&](float distance)
	{ return CascadeMath::ComputeFit(inv, kNear, kFar, kSun, 4, 0.7f, 1024, 25.0f, 0.0f, distance); };
	REQUIRE(fit(50.0f).Splits[3] == Approx(50.0f));
	REQUIRE(fit(50.0f).Radius[0] < fit(0.0f).Radius[0]);
	REQUIRE(fit(0.0f).Splits[3] == Approx(kFar));
	REQUIRE(fit(10.0f * kFar).Splits[3] == Approx(kFar));
	// The slices stay view depths of the real camera, not of one whose far plane is the shadow distance.
	for (const glm::vec3& p : CascadeMath::SliceCorners(inv, kNear, kFar, kNear, fit(50.0f).Splits[0]))
	{
		const glm::vec4 clip = fit(50.0f).ViewProj[0] * glm::vec4(p, 1.0f);
		REQUIRE(std::abs(clip.x) <= 1.001f);
		REQUIRE(std::abs(clip.y) <= 1.001f);
	}
}

TEST_CASE("cascade depth bias: a fixed fraction of each cascade's width in world units", "[cascade]")
{
	const auto inv = glm::inverse(CameraViewProj({0, 5, 0}));
	const CascadeMath::CascadeFit fit = CascadeMath::ComputeFit(inv, kNear, 100.0f, kSun, 4, 0.7f, 1024, 40.0f);
	const CascadeMath::ShadingBlock b = CascadeMath::MakeShading(fit);
	for (uint32_t i = 0; i < fit.Count; ++i)
	{
		// The range is the one the matrix maps onto NDC depth [0, 1].
		const glm::vec4 a = fit.ViewProj[i] * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
		const glm::vec4 c = fit.ViewProj[i] * glm::vec4(kSun, 1.0f);
		REQUIRE(c.z - a.z == Approx(1.0f / fit.DepthRange[i]).epsilon(1e-3));
		REQUIRE(b.DepthBiasScale[static_cast<int>(i)] * fit.DepthRange[i] == Approx(2.0f * fit.Radius[i]));
	}
}
