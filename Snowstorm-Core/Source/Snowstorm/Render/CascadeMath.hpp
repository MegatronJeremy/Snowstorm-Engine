#pragma once

#include "Snowstorm/Render/ShadowAtlasMath.hpp"

#include <array>
#include <cmath>
#include <cstdint>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "Snowstorm/Math/Frustum.hpp"

namespace Snowstorm::CascadeMath
{
	constexpr uint32_t kMaxCascades = 4;

	struct Sphere
	{
		glm::vec3 Center{0.0f};
		float Radius = 0.0f;
	};

	// Practical split scheme (Zhang PSSM, GPU Gems 3 ch. 10): lambda 0 is uniform, 1 is logarithmic.
	// Entry i is the view-space far distance of cascade i; the last entry is exactly `farZ`.
	inline std::array<float, kMaxCascades> ComputeSplits(float nearZ, float farZ, uint32_t count, float lambda)
	{
		std::array<float, kMaxCascades> splits{};
		count = glm::clamp(count, 1u, kMaxCascades);
		for (uint32_t i = 0; i < count; ++i)
		{
			const float t = static_cast<float>(i + 1) / static_cast<float>(count);
			const float logSplit = nearZ * std::pow(farZ / nearZ, t);
			const float uniSplit = nearZ + (farZ - nearZ) * t;
			splits[i] = (i + 1 == count) ? farZ : glm::mix(uniSplit, logSplit, lambda);
		}
		for (uint32_t i = count; i < kMaxCascades; ++i)
		{
			splits[i] = farZ;
		}
		return splits;
	}

	// The 8 world-space corners of the camera frustum between view depths `sliceNear` and `sliceFar`.
	// `invViewProj` inverts a right-handed, zero-to-one depth projection with the given near/far; view depth is
	// linear along each corner ray, so slices interpolate between the near and far plane corners.
	inline std::array<glm::vec3, 8> SliceCorners(const glm::mat4& invViewProj, float camNear, float camFar,
	                                             float sliceNear, float sliceFar)
	{
		std::array<glm::vec3, 8> out{};
		const float span = camFar - camNear;
		const float t0 = (sliceNear - camNear) / span;
		const float t1 = (sliceFar - camNear) / span;
		uint32_t k = 0;
		for (int y = -1; y <= 1; y += 2)
		{
			for (int x = -1; x <= 1; x += 2)
			{
				glm::vec4 n = invViewProj * glm::vec4(static_cast<float>(x), static_cast<float>(y), 0.0f, 1.0f);
				glm::vec4 f = invViewProj * glm::vec4(static_cast<float>(x), static_cast<float>(y), 1.0f, 1.0f);
				const glm::vec3 np = glm::vec3(n) / n.w;
				const glm::vec3 fp = glm::vec3(f) / f.w;
				out[k] = glm::mix(np, fp, t0);
				out[k + 4] = glm::mix(np, fp, t1);
				++k;
			}
		}
		return out;
	}

	// Centroid-centred sphere. Its radius does not change when the camera rotates, which is what keeps the
	// shadow texel size constant. The radius is rounded up to `radiusStep` so it does not breathe.
	inline Sphere FitSphere(const std::array<glm::vec3, 8>& corners, float radiusStep = 1.0f / 16.0f)
	{
		glm::vec3 c(0.0f);
		for (const glm::vec3& p : corners)
		{
			c += p;
		}
		c /= 8.0f;
		float r = 0.0f;
		for (const glm::vec3& p : corners)
		{
			r = glm::max(r, glm::length(p - c));
		}
		return {c, std::ceil(r / radiusStep) * radiusStep};
	}

	// Ortho light view-projection for one cascade. The slice centre is snapped to whole shadow texels in light
	// space, so camera translation below one texel leaves the matrix unchanged. `casterPullback` moves the
	// near plane toward the sun so casters outside the slice still land in the map.
	inline glm::mat4 CascadeViewProj(const Sphere& s, const glm::vec3& lightDir, uint32_t tileResolution,
	                                 float casterPullback)
	{
		const glm::vec3 dir = glm::normalize(lightDir);
		const glm::vec3 up = (glm::abs(dir.y) > 0.99f) ? glm::vec3(0.0f, 0.0f, 1.0f) : glm::vec3(0.0f, 1.0f, 0.0f);

		const glm::mat4 rot = glm::lookAtRH(glm::vec3(0.0f), dir, up);
		const float texel = 2.0f * s.Radius / static_cast<float>(tileResolution);
		glm::vec3 centerLS = glm::vec3(rot * glm::vec4(s.Center, 1.0f));
		centerLS.x = std::floor(centerLS.x / texel + 0.5f) * texel;
		centerLS.y = std::floor(centerLS.y / texel + 0.5f) * texel;
		const glm::vec3 snapped = glm::vec3(glm::inverse(rot) * glm::vec4(centerLS, 1.0f));

		const float back = s.Radius + casterPullback;
		const glm::mat4 view = glm::lookAtRH(snapped - dir * back, snapped, up);
		const glm::mat4 proj =
		    glm::orthoRH_ZO(-s.Radius, s.Radius, -s.Radius, s.Radius, 0.0f, back + s.Radius);
		return proj * view;
	}

	// Whether a world-space box can put depth into the cascade whose light-space volume is `cascade`
	// (Frustum::FromViewProjection of its ViewProj). The near plane is tested because depth clamp is off, so
	// geometry past it is clipped. CascadeViewProj's casterPullback is what admits casters toward the sun.
	// Enabling depth clamp for the shadow pipelines would require exempting Frustum::Near here. A box with no
	// extent stands for bounds that were never computed, so it is always kept.
	inline bool CastsIntoCascade(const Frustum& cascade, const AABB& box)
	{
		return box.Min == box.Max || cascade.IntersectsAABB(box);
	}

	// World-space size of one shadow texel for a sphere-fit map of `radius`.
	inline float TexelWorldSize(float radius, uint32_t tileResolution)
	{
		return 2.0f * radius / static_cast<float>(tileResolution);
	}

	// Cascades share one square atlas of kCascadeAtlasCols^2 tiles, tile i holding cascade i (row-major).
	constexpr uint32_t kCascadeAtlasCols = 2;

	struct TileRect
	{
		uint32_t X = 0, Y = 0, Size = 0; // pixels
	};

	inline TileRect AtlasTile(uint32_t cascade, uint32_t tileResolution)
	{
		return {(cascade % kCascadeAtlasCols) * tileResolution, (cascade / kCascadeAtlasCols) * tileResolution,
		        tileResolution};
	}

	// UV rect of tile `cascade`: xy offset, zw scale, the layout SampleShadowFactor takes for the spot atlas.
	inline glm::vec4 AtlasUvRect(uint32_t cascade)
	{
		return ShadowAtlasTileUv(cascade, kCascadeAtlasCols);
	}

	// Normal-offset multiplier of cascade i against cascade 0: it is a world distance that has to grow with the
	// texel size (equal tile resolutions, hence the radius ratio).
	inline float BiasScale(float radius, float radius0)
	{
		return radius0 > 0.0f ? radius / radius0 : 1.0f;
	}

	struct CascadeFit
	{
		uint32_t Count = 0;
		std::array<float, kMaxCascades> Splits{};
		float Near = 0.0f;
		// View depth where cascade i starts cross-fading into i + 1. Equal to Splits[i] when it has no band.
		std::array<float, kMaxCascades> BlendStart{};
		std::array<float, kMaxCascades> Radius{};
		// World-space length of each map's depth range: what one unit of NDC depth bias spans.
		std::array<float, kMaxCascades> DepthRange{};
		std::array<glm::mat4, kMaxCascades> ViewProj{};
	};

	// Whole per-frame fit: splits, slice corners, sphere and snapped matrix for each cascade.
	// `blend` is the fraction of each cascade's depth range that cross-fades into the next one.
	// `shadowDistance` is the view depth of the last split, capped at `camFar` (0 = `camFar`).
	inline CascadeFit ComputeFit(const glm::mat4& invViewProj, float camNear, float camFar, const glm::vec3& lightDir,
	                             uint32_t count, float lambda, uint32_t tileResolution, float casterPullback,
	                             float blend = 0.0f, float shadowDistance = 0.0f)
	{
		CascadeFit fit;
		fit.Count = glm::clamp(count, 1u, kMaxCascades);
		const float shadowFar =
		    shadowDistance > 0.0f ? glm::clamp(shadowDistance, glm::min(2.0f * camNear, camFar), camFar) : camFar;
		fit.Splits = ComputeSplits(camNear, shadowFar, fit.Count, lambda);
		fit.Near = camNear;
		fit.BlendStart = fit.Splits;
		float sliceNear = camNear;
		float cascadeNear = camNear;
		for (uint32_t i = 0; i < fit.Count; ++i)
		{
			const Sphere s = FitSphere(SliceCorners(invViewProj, camNear, camFar, sliceNear, fit.Splits[i]));
			fit.Radius[i] = s.Radius;
			fit.DepthRange[i] = 2.0f * s.Radius + casterPullback;
			fit.ViewProj[i] = CascadeViewProj(s, lightDir, tileResolution, casterPullback);
			if (i + 1 < fit.Count)
			{
				fit.BlendStart[i] -= (fit.Splits[i] - cascadeNear) * glm::clamp(blend, 0.0f, 1.0f);
			}
			// The next slice starts at the band, so its map covers every fragment that samples it.
			sliceNear = fit.BlendStart[i];
			cascadeNear = fit.Splits[i];
		}
		return fit;
	}

	// What the shader reads per frame: matrices, atlas rects, splits and bias scales for the cascades.
	struct ShadingBlock
	{
		uint32_t Count = 0;
		std::array<glm::mat4, kMaxCascades> ViewProj{};
		std::array<glm::vec4, kMaxCascades> AtlasRect{};
		glm::vec4 Splits{0.0f};
		glm::vec4 BiasScale{1.0f};      // normal offset, relative to cascade 0
		glm::vec4 DepthBiasScale{1.0f}; // NDC depth bias, relative to the single sun map
		glm::vec4 BlendStart{0.0f};
		float FadeStart = 0.0f; // view depth where the sun starts fading to unshadowed at the last split
	};

	// `fade` is the fraction of the shadowed depth range, ending at the last split, over which shadows fade out.
	inline ShadingBlock MakeShading(const CascadeFit& fit, float fade = 0.0f)
	{
		ShadingBlock b;
		b.Count = fit.Count;
		for (uint32_t i = 0; i < kMaxCascades; ++i)
		{
			const bool used = i < fit.Count;
			b.ViewProj[i] = used ? fit.ViewProj[i] : glm::mat4(1.0f);
			b.AtlasRect[i] = AtlasUvRect(i);
			b.Splits[static_cast<int>(i)] = fit.Splits[i];
			b.BlendStart[static_cast<int>(i)] = fit.BlendStart[i];
			b.BiasScale[static_cast<int>(i)] = used ? BiasScale(fit.Radius[i], fit.Radius[0]) : 1.0f;
			// The single sun map's depth range is its width, so ShadowBias there is that fraction of the width
			// in world units. The same fraction of the cascade's width keeps the bias proportional to its texel.
			b.DepthBiasScale[static_cast<int>(i)] = used ? 2.0f * fit.Radius[i] / fit.DepthRange[i] : 1.0f;
		}
		const float last = fit.Splits[kMaxCascades - 1];
		b.FadeStart = last - (last - fit.Near) * glm::clamp(fade, 0.0f, 1.0f);
		return b;
	}

	// First cascade whose far split covers `viewDepth`; `count` when it is past the last (unshadowed).
	// Mirrors the selection loop in DefaultLit.frag.hlsl SelectSunCascade.
	inline uint32_t SelectCascade(const glm::vec4& splits, uint32_t count, float viewDepth)
	{
		for (uint32_t i = 0; i < count; ++i)
		{
			if (viewDepth < splits[static_cast<int>(i)])
			{
				return i;
			}
		}
		return count;
	}

	// Which cascades a fragment samples and how the results mix:
	// lerp(lerp(vis[Cascade], vis[Cascade + 1], Blend), 1, Fade). Cascade + 1 is only sampled when Blend > 0.
	struct SampleWeights
	{
		uint32_t Cascade = 0; // == Count past the last split (unshadowed)
		float Blend = 0.0f;
		float Fade = 0.0f;
	};

	// Mirrors the weights in DefaultLit.frag.hlsl SelectSunCascade.
	inline SampleWeights ComputeSampleWeights(const ShadingBlock& b, float viewDepth)
	{
		SampleWeights w;
		w.Cascade = SelectCascade(b.Splits, b.Count, viewDepth);
		if (w.Cascade == b.Count)
		{
			return w;
		}
		const int c = static_cast<int>(w.Cascade);
		// Strict comparisons: with no band the start equals the split, so neither divides by zero.
		if (viewDepth > b.BlendStart[c])
		{
			w.Blend = (viewDepth - b.BlendStart[c]) / (b.Splits[c] - b.BlendStart[c]);
		}
		if (viewDepth > b.FadeStart)
		{
			w.Fade = (viewDepth - b.FadeStart) / (b.Splits.w - b.FadeStart);
		}
		return w;
	}
}
