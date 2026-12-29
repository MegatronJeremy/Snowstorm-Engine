// Reference path tracer, compute stage (#153). The ground-truth mode the thesis measures every real-time
// technique (SSAO/SSR/GI/reflections + their denoisers) against: a brute-force unidirectional path tracer
// with next-event estimation to the sun, a metallic-roughness microfacet BSDF (GGX specular + Lambert
// diffuse), multi-bounce indirect, Russian roulette, and progressive accumulation into a persistent HDR
// buffer while the camera is static. NOT real-time: this converges over many frames and is the correctness
// anchor, not a shipped renderer path.
//
// Environment: on a ray miss we add the analytic sky WITHOUT the sun disk (EvaluateSky with toSun = 0). The
// sun itself is a delta directional light handled EXACTLY by NEE (a shadow ray) at every hit, so gathering it
// from the environment too would double-count it and add huge variance (few continuation rays hit the tiny
// disk). Emissive surfaces are added on hit. Indirect light (GI, reflections, AO) all emerge from the
// multi-bounce BSDF-sampled continuation, so this is the reference for ALL of those at once.
//
// Set 0 = this pass's own resources; set 3 = bindless Textures/Cubemaps/SceneTLAS (gap-filled). Compiled only
// in the SS_RAYTRACING permutation (RayQuery). Mirrors the GI/Reflection compute passes' plumbing; the full
// per-hit material comes from the #153 PBR block appended to the geometry table (GeoRecord).

static const float PI = 3.14159265359;
static const float INV_PI = 0.31830988618;

// ---- Set 0 ----
[[vk::image_format("rgba32f")]] RWTexture2D<float4> AccumOut : register(u0, space0); // running MEAN radiance in .rgb
SamplerState LinearSampler : register(s2, space0);

cbuffer PTCB : register(b1, space0)
{
	float4x4 InvViewProj; // clip -> world (primary ray reconstruction)
	float3 CameraPosition;
	float SunCosThetaMax; // cos of the sun's angular RADIUS (finite disk for NEE); 1 = delta (hot-dot risk)

	uint2 OutSize;         // full-res dispatch dimensions
	uint BaseSampleCount;  // samples already accumulated before this frame (0 on reset)
	uint SamplesPerFrame;  // new paths this dispatch

	uint MaxBounces;
	uint Reset;            // 1 = first frame after a camera/scene change (overwrite, don't blend)
	uint LightCount;       // 0 = no sun
	uint FrameCounter;     // decorrelates the RNG seed across frames

	float3 SunDirection;   // world-space direction the light points (FROM the sun)
	float SunIntensity;
	float3 SunColor;
	float ShadowStrength;

	float3 SkyZenithColor;
	float LightSourceRadius; // point/spot light physical radius (finite size for NEE); 0 = delta (hot-dot risk)
	float3 SkyHorizonColor;
	float MaxBounceWeight; // path regularization: max per-bounce BSDF weight (0 = off); render.pathtrace.weightclamp
	float3 GroundColor;
	float FireflyClamp; // per-sample radiance clamp (0 = unbounded); render.pathtrace.clamp

	uint ReflGeoTableAddrLo; // geometry-table device address (lo/hi)
	uint ReflGeoTableAddrHi;
	uint PointCount; // # valid point lights below
	uint SpotCount;  // # valid spot lights below

	uint EnvNee; // 1 = environment (sky) NEE + MIS enabled (render.pathtrace.envnee)
	uint Sampler; // 0 = PCG white noise, 1 = Owen-scrambled Sobol (render.pathtrace.sampler)
	uint ValidReflection; // 1 = specular lobe uses Cycles' ensure_valid_reflection normal (render.pathtrace.validreflection)
	uint _ptPad2;

	uint EmissiveNee;      // 1 = emissive-triangle NEE + MIS (render.pathtrace.emissivenee)
	uint EmissiveCount;    // entries in the emissive triangle list
	uint EmissiveAddrLo;   // emissive triangle list device address (lo/hi)
	uint EmissiveAddrHi;

	// Positional lights for NEE, world space, raw-packed into float4 rows (avoids struct cbuffer packing
	// surprises). Point: [2i] = xyz position, w range; [2i+1] = xyz color, w intensity. Max 16.
	float4 PointLights[32];
	// Spot: [4i] = pos.xyz, range; [4i+1] = color.xyz, intensity; [4i+2] = dir.xyz, cosInner; [4i+3].x = cosOuter. Max 16.
	float4 SpotLights[64];
};

static const uint MAX_PT_POINT_LIGHTS = 16u;
static const uint MAX_PT_SPOT_LIGHTS = 16u;

// Smooth inverse-square attenuation with a UE-style range cutoff (windowed so it reaches 0 at Range).
float PositionalAttenuation(float dist, float range)
{
	float atten = 1.0 / max(dist * dist, 1e-4);
	if (range > 0.0)
	{
		const float t = saturate(1.0 - pow(dist / range, 4.0));
		atten *= t * t;
	}
	return atten;
}

// Set 3 bindless + geometry-table decode + cutout any-hit. Textures[] must precede the RTGeometry include.
Texture2D Textures[] : register(t0, space3);
TextureCube Cubemaps[] : register(t1, space3);
RaytracingAccelerationStructure SceneTLAS : register(t2, space3);
#include "Include/RTGeometry.hlsli"
#include "Include/NormalEncode.hlsli"
#include "Include/SkyCommon.hlsli" // EvaluateSky

uint64_t GeoTableAddress()
{
	return (uint64_t(ReflGeoTableAddrHi) << 32) | uint64_t(ReflGeoTableAddrLo);
}

// -------- RNG: PCG hash, deterministic per (pixel, global sample index) so a converged frame is reproducible.
uint PcgHash(uint v)
{
	uint state = v * 747796405u + 2891336453u;
	uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
	return (word >> 22u) ^ word;
}
#include "Include/PtSampler.hlsli"

// Sampler 1 draws decision `slot` of bounce `bounce` from a fixed pair id, so an early-terminated path or a
// different light count never shifts a later decision's dimension. Slot 0 of "bounce 0" is the pixel jitter.
static const uint PT_SLOT_SUN = 0u;
static const uint PT_SLOT_ENV = 1u;
static const uint PT_SLOT_LOBE = 2u;
static const uint PT_SLOT_BSDF = 3u;
static const uint PT_SLOT_RR = 4u;
static const uint PT_SLOT_POINT = 5u;
static const uint PT_SLOT_SPOT = PT_SLOT_POINT + MAX_PT_POINT_LIGHTS;
static const uint PT_SLOT_EMISSIVE_PICK = PT_SLOT_SPOT + MAX_PT_SPOT_LIGHTS;
static const uint PT_SLOT_EMISSIVE_TRI = PT_SLOT_EMISSIVE_PICK + 1u;
static const uint PT_SLOTS_PER_BOUNCE = PT_SLOT_EMISSIVE_TRI + 1u;

struct Rng
{
	uint s;
	uint mode;
	uint pixelSeed;
	uint index;
	uint bounce;
};
Rng SeedRng(uint2 px, uint sampleIdx)
{
	Rng r;
	r.mode = Sampler;
	r.pixelSeed = PcgHash(px.x * 1973u + px.y * 9277u + 1u);
	r.index = sampleIdx;
	r.bounce = 0u;
	// Sampler 1 must not depend on FrameCounter: the stream is a function of (pixel, sample index) so a Reset replays it.
	r.s = PcgHash(px.x * 1973u + px.y * 9277u + sampleIdx * 26699u + ((Sampler == 0u) ? FrameCounter * 60493u : 0u) + 1u);
	return r;
}
float NextFloat(inout Rng r)
{
	r.s = r.s * 747796405u + 2891336453u;
	uint word = ((r.s >> ((r.s >> 28u) + 4u)) ^ r.s) * 277803737u;
	return float((word >> 22u) ^ word) * (1.0 / 4294967296.0);
}

float2 Next2(inout Rng r, uint slot)
{
	if (r.mode == 0u)
	{
		const float a = NextFloat(r);
		const float b = NextFloat(r);
		return float2(a, b);
	}
	return PtSample2D(r.index, 1u + r.bounce * PT_SLOTS_PER_BOUNCE + slot, r.pixelSeed);
}
float Next1(inout Rng r, uint slot)
{
	return (r.mode == 0u) ? NextFloat(r) : Next2(r, slot).x;
}

// OnbFromNormal / ToWorld / SampleCone live in Include/LightSampling.hlsli, shared with the two real-time
// shadow paths so all three sample a light's cone identically.
#include "Include/LightSampling.hlsli"

// Robust ray-origin offset (Wächter & Binder, "A Fast and Robust Method for Avoiding Self-Intersection",
// Ray Tracing Gems ch.6). Scales the offset with the surface's world-coordinate magnitude via integer ULP
// arithmetic, so it self-adapts to scene scale instead of a fixed epsilon (which is too small on large
// scenes like Sponza -> bounce/shadow rays re-hit the surface they left -> fixed bright/dark specks). This is
// THE production fix for self-intersection on scaled/instanced geometry; it needs no traversal changes.
float3 OffsetRay(float3 p, float3 n)
{
	const float intScale = 256.0;
	const float floatScale = 1.0 / 65536.0;
	const float origin = 1.0 / 32.0;
	const int3 ofI = int3(intScale * n);
	const float3 pI = asfloat(asint(p) + int3(p.x < 0.0 ? -ofI.x : ofI.x,
	                                          p.y < 0.0 ? -ofI.y : ofI.y,
	                                          p.z < 0.0 ? -ofI.z : ofI.z));
	return float3(abs(p.x) < origin ? p.x + floatScale * n.x : pI.x,
	              abs(p.y) < origin ? p.y + floatScale * n.y : pI.y,
	              abs(p.z) < origin ? p.z + floatScale * n.z : pI.z);
}

// -------- Microfacet terms (metallic-roughness, GGX / Smith / Schlick).
float D_GGX(float NoH, float a)
{
	const float a2 = a * a;
	const float d = (NoH * NoH) * (a2 - 1.0) + 1.0;
	return a2 / max(PI * d * d, 1e-8);
}
float V_SmithGGX(float NoV, float NoL, float a)
{
	// Height-correlated Smith visibility (Heitz 2014), a = alpha = roughness^2. Returns V = G / (4 NoV NoL),
	// i.e. it already folds in the BRDF's 1/(4 NoV NoL) denominator, so specular = D * V * F. Exact (not the
	// Schlick-GGX approximation), the production-standard geometry term.
	const float a2 = a * a;
	const float gv = NoL * sqrt(NoV * NoV * (1.0 - a2) + a2);
	const float gl = NoV * sqrt(NoL * NoL * (1.0 - a2) + a2);
	return 0.5 / max(gv + gl, 1e-6);
}

// Estevez et al. 2019 (Ray Tracing Gems ch.12) shadow-terminator softening. The interpolated/normal-mapped
// shading normal Ns diverges from the flat geometric normal Ng; near the terminator that produces the abrupt
// black facet fringe. This returns 1 where they agree and falls smoothly to 0 as the light grazes the
// GEOMETRIC surface, guessing a microfacet roughness from the divergence and applying a Smith G1. Applied to
// the direct (NEE) contributions.
float TerminatorG(float3 Ng, float3 Ns, float3 L)
{
	const float cosi = dot(Ns, L);
	if (cosi <= 0.0)
	{
		return 0.0;
	}
	const float cosd = min(abs(dot(Ng, Ns)), 1.0);
	const float cosd2 = cosd * cosd;
	const float tan2d = (1.0 - cosd2) / max(cosd2, 1e-6);
	const float alpha2 = saturate(0.125 * tan2d);
	const float cosi2 = cosi * cosi;
	const float tan2i = (1.0 - cosi2) / max(cosi2, 1e-6);
	return 2.0 / (1.0 + sqrt(1.0 + alpha2 * tan2i));
}
float3 F_Schlick(float VoH, float3 f0)
{
	return f0 + (float3(1.0, 1.0, 1.0) - f0) * pow(saturate(1.0 - VoH), 5.0);
}

struct Hit
{
	bool valid;
	float3 pos;
	float3 Ng;      // geometric normal (world)
	float3 N;       // shading normal (normal-mapped if a map exists)
	float3 albedo;  // base color * albedo tex
	float metallic;
	float roughness; // perceptual, clamped
	float3 emissive;
};

// Closest-hit trace with cutout alpha (masked instances are FORCE_NON_OPAQUE -> surfaced as candidates).
bool TraceClosest(float3 origin, float3 dir, float tMax, uint64_t tableAddr, out uint instId, out uint prim, out float2 bary, out float t)
{
	// Initialize the out params so the early `return false` (miss) path leaves them defined (callers gate on the
	// return, but this silences the DXC -Wparameter-usage warning and is correct either way).
	instId = 0u;
	prim = 0u;
	bary = float2(0.0, 0.0);
	t = 0.0;

	RayDesc ray;
	ray.Origin = origin;
	ray.Direction = dir;
	ray.TMin = 1e-4;
	ray.TMax = tMax;
	RayQuery<RAY_FLAG_NONE> q;
	q.TraceRayInline(SceneTLAS, RAY_FLAG_NONE, 0xFF, ray);
	while (q.Proceed())
	{
		if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
		    RTCommitCandidate(tableAddr, q.CandidateInstanceID(), q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics(), LinearSampler))
		{
			q.CommitNonOpaqueTriangleHit();
		}
	}
	if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
	{
		return false;
	}
	instId = q.CommittedInstanceID();
	prim = q.CommittedPrimitiveIndex();
	bary = q.CommittedTriangleBarycentrics();
	t = q.CommittedRayT();
	return true;
}

float RTShadow(float3 pos, float3 Ng, float3 L, float tMax, uint64_t tableAddr)
{
	uint i;
	uint p;
	float2 b;
	float tt;
	// Scale-aware offset off the surface (see OffsetRay) so the shadow ray doesn't self-intersect on large scenes.
	const float3 o = OffsetRay(pos, Ng);
	// Occluded if anything lies between the surface and the light (tMax = light distance; 1e30 for the sun).
	return TraceClosest(o, L, tMax, tableAddr, i, p, b, tt) ? (1.0 - ShadowStrength) : 1.0;
}

// Object-space vertex POSITION (float3 @ offset 0 in the 48-byte Vertex) by device address (#153): used to
// derive the TRUE flat triangle normal for the ray offset + shadow-terminator handling.
float3 LoadVertexPos(uint64_t vertexAddr, uint index)
{
	const uint64_t a = vertexAddr + uint64_t(index) * 48ull;
	return float3(vk::RawBufferLoad<float>(a, 4), vk::RawBufferLoad<float>(a + 4, 4), vk::RawBufferLoad<float>(a + 8, 4));
}

// Object-space vertex TANGENT (float4 @ offset 32 in the 48-byte Vertex: xyz direction, w bitangent handedness,
// the glTF/assimp convention). Used to build the TBN for normal mapping so the reference has the same bump
// detail as the real-time forward path (matches Mesh.vert's o.TangentWS).
float4 LoadVertexTangent(uint64_t vertexAddr, uint index)
{
	const uint64_t a = vertexAddr + uint64_t(index) * 48ull + 32ull;
	return float4(vk::RawBufferLoad<float>(a, 4), vk::RawBufferLoad<float>(a + 4, 4), vk::RawBufferLoad<float>(a + 8, 4), vk::RawBufferLoad<float>(a + 12, 4));
}

// Cycles ensure_valid_reflection (Render/ValidReflection.hpp is the tested CPU mirror, so keep them identical).
float3 EnsureValidReflection(float3 Ng, float3 I, float3 N)
{
	const float3 R = 2.0 * dot(N, I) * N - I;
	const float threshold = min(0.9 * dot(Ng, I), 0.01);
	if (dot(Ng, R) >= threshold)
	{
		return N;
	}
	const float NdotNg = dot(N, Ng);
	const float3 xRaw = N - NdotNg * Ng;
	if (dot(xRaw, xRaw) < 1e-12)
	{
		return Ng;
	}
	const float3 X = normalize(xRaw);
	const float Ix = dot(I, X);
	const float Iz = dot(I, Ng);
	const float A = Ix * Ix + Iz * Iz;
	const float b = sqrt(max(Ix * Ix * (A - threshold * threshold), 0.0));
	const float c = Iz * threshold + A;
	const float fac = 0.5 / A;
	const float origX = sqrt(max(1.0 - NdotNg * NdotNg, 0.0));
	float bestDot = -2.0;
	float3 best = Ng;
	[loop] for (uint k = 0; k < 2; ++k)
	{
		const float z = fac * (k == 0 ? c + b : c - b);
		if (!(z > 1e-5 && z <= 1.0 + 1e-5))
		{
			continue;
		}
		const float nz = sqrt(min(z, 1.0));
		const float nx = sqrt(max(1.0 - z, 0.0));
		const float3 Nn = nx * X + nz * Ng;
		const float3 Rn = 2.0 * dot(Nn, I) * Nn - I;
		if (dot(Ng, Rn) < threshold - 1e-4)
		{
			continue;
		}
		const float closeness = nx * origX + nz * NdotNg;
		if (closeness > bestDot)
		{
			bestDot = closeness;
			best = Nn;
		}
	}
	return best;
}

// Resolve a committed hit to the full PBR surface via the geometry table (#153 PBR block).
Hit ResolvePbrHit(uint64_t tableAddr, uint instId, uint prim, float2 bary, float3 rayDir, float3 hitPos)
{
	Hit h;
	h.valid = true;
	h.pos = hitPos;

	const GeoRecord rec = LoadGeoRecord(tableAddr, instId);
	const uint64_t idxBase = rec.IndexAddress + uint64_t(prim) * 12ull;
	const uint i0 = vk::RawBufferLoad<uint>(idxBase + 0, 4);
	const uint i1 = vk::RawBufferLoad<uint>(idxBase + 4, 4);
	const uint i2 = vk::RawBufferLoad<uint>(idxBase + 8, 4);
	const float w = 1.0 - bary.x - bary.y;
	const float2 uv = w * LoadVertexUV(rec.VertexAddress, i0) + bary.x * LoadVertexUV(rec.VertexAddress, i1) + bary.y * LoadVertexUV(rec.VertexAddress, i2);

	// Shading normal = interpolated vertex normals (smooth), optionally perturbed by the normal map. Geometric
	// normal = the TRUE flat triangle normal (cross of the two edges). Using the FLAT normal for the ray offset
	// avoids the self-shadow "black aliasing" the interpolated normal causes on faceted geometry; the residual
	// grazing terminator is softened by TerminatorG (Estevez) at the NEE sites.
	const float3 nObj = w * LoadVertexNormal(rec.VertexAddress, i0) + bary.x * LoadVertexNormal(rec.VertexAddress, i1) + bary.y * LoadVertexNormal(rec.VertexAddress, i2);
	const float3 e0 = LoadVertexPos(rec.VertexAddress, i1) - LoadVertexPos(rec.VertexAddress, i0);
	const float3 e1 = LoadVertexPos(rec.VertexAddress, i2) - LoadVertexPos(rec.VertexAddress, i0);
	float3 Ng = normalize(mul(cross(e0, e1), (float3x3)rec.Model)); // flat geometric normal (world)
	float3 Ns = normalize(mul(nObj, (float3x3)rec.Model));          // smooth shading normal (world)
	// Face the geometric normal toward the incoming ray, then keep the shading normal in that same hemisphere.
	if (dot(Ng, rayDir) > 0.0)
	{
		Ng = -Ng;
	}
	if (dot(Ns, Ng) < 0.0)
	{
		Ns = -Ns;
	}

	// Normal mapping: perturb Ns by the tangent-space normal map, matching the real-time forward's ResolveNormal
	// so the reference carries the same bump detail for the A/B comparison. Build the TBN from the interpolated
	// vertex tangent (Gram-Schmidt vs Ns), and keep the mapped normal in the geometric hemisphere (a too-extreme
	// map that flips below the surface is discarded for this hit rather than producing a black self-shadow).
	if (rec.NormalTextureIndex != 0)
	{
		const float4 tObj = w * LoadVertexTangent(rec.VertexAddress, i0) + bary.x * LoadVertexTangent(rec.VertexAddress, i1) + bary.y * LoadVertexTangent(rec.VertexAddress, i2);
		float3 T = normalize(mul(tObj.xyz, (float3x3)rec.Model));
		T = normalize(T - Ns * dot(Ns, T)); // orthonormalize against the shading normal
		if (dot(T, T) > 0.0)
		{
			const float3 B = cross(Ns, T) * (tObj.w < 0.0 ? -1.0 : 1.0);
			const float3 s = DecodeTangentNormal(Textures[NonUniformResourceIndex(rec.NormalTextureIndex)].SampleLevel(LinearSampler, uv, 0).xyz);
			const float3 Nm = normalize(s.x * T + s.y * B + s.z * Ns);
			if (dot(Nm, Ng) > 0.0)
			{
				Ns = Nm;
			}
		}
	}

	// Robust shading-normal adaptation. A grazing interpolated/normal-mapped shading normal can tilt past the
	// silhouette so it faces AWAY from the viewer (dot(Ns, V) <= 0), which makes the microfacet BSDF undefined:
	// EvalBsdf/SampleBsdf then return black, producing a dark rim on every silhouette (foliage worst, since the
	// normal map pushes Ns furthest off the geometric normal). Bend Ns just into the view hemisphere so NoV > 0.
	// This is the load-bearing part of Cycles' ensure_valid_reflection / Schussler 2017 (which additionally keep
	// the specular reflection above the surface); it removes the rim. V = -rayDir (points back toward the camera
	// / previous path vertex).
	const float3 V = -rayDir;
	const float NoVs = dot(Ns, V);
	if (NoVs < 1e-3)
	{
		Ns = normalize(Ns + V * (1e-3 - NoVs)); // dot(Ns + V*(eps - NoVs), V) = eps > 0
	}

	h.Ng = Ng; // flat: ray offsets + shadow-ray origin + terminator reference
	h.N = Ns;  // shading normal (normal-mapped, view-hemisphere-adapted): BRDF shading

	float3 albedo = rec.BaseColor.rgb;
	if (rec.AlbedoTextureIndex != 0)
	{
		albedo *= Textures[NonUniformResourceIndex(rec.AlbedoTextureIndex)].SampleLevel(LinearSampler, uv, 0).rgb;
	}
	h.albedo = albedo;

	float metallic = rec.Metallic;
	float roughness = rec.Roughness;
	if (rec.MetallicRoughnessTextureIndex != 0)
	{
		const float3 mr = Textures[NonUniformResourceIndex(rec.MetallicRoughnessTextureIndex)].SampleLevel(LinearSampler, uv, 0).rgb;
		roughness *= mr.g; // glTF packing: roughness in G, metallic in B
		metallic *= mr.b;
	}
	h.metallic = saturate(metallic);
	h.roughness = clamp(roughness, 0.04, 1.0);

	float3 emissive = rec.Emissive;
	if (rec.EmissiveTextureIndex != 0)
	{
		emissive *= Textures[NonUniformResourceIndex(rec.EmissiveTextureIndex)].SampleLevel(LinearSampler, uv, 0).rgb;
	}
	h.emissive = emissive;
	return h;
}

// Normal of the specular lobe. Derived where needed: a Hit field would stay live across the whole bounce loop.
float3 SpecularNormal(Hit h, float3 V)
{
	return (ValidReflection != 0u) ? EnsureValidReflection(h.Ng, V, h.N) : h.N;
}

// Evaluate the full BSDF (diffuse + specular) for a given L, returning brdf * NoL (radiance weight).
// Each lobe takes its cosine from its own normal: a specular BRDF built on Nr but weighted by dot(h.N, L) gains
// energy by dot(h.N, L) / dot(Nr, L), which is unbounded at grazing.
float3 EvalBsdf(Hit h, float3 Nr, float3 V, float3 L)
{
	const float NoL = dot(h.N, L);
	const float NoV = dot(h.N, V);
	if (NoL <= 0.0 || NoV <= 0.0)
	{
		return float3(0.0, 0.0, 0.0);
	}
	const float3 H = normalize(V + L);
	const float NoLr = dot(Nr, L);
	const float NoVr = dot(Nr, V);
	const float NoH = saturate(dot(Nr, H));
	const float VoH = saturate(dot(V, H));

	const float3 f0 = lerp(float3(0.04, 0.04, 0.04), h.albedo, h.metallic);
	const float3 diffuse = h.albedo * (1.0 - h.metallic) * INV_PI;

	float3 spec = float3(0.0, 0.0, 0.0);
	if (NoLr > 0.0 && NoVr > 0.0)
	{
		const float a = h.roughness * h.roughness;
		const float D = D_GGX(NoH, a);
		const float Vis = V_SmithGGX(saturate(NoVr), saturate(NoLr), a);
		const float3 F = F_Schlick(VoH, f0);
		spec = D * Vis * F * NoLr; // height-correlated Smith V already includes the 1/(4 NoV NoL) denominator
	}

	return diffuse * NoL + spec;
}

// Solid-angle pdf of the BSDF sampler for an arbitrary L (the mixture pdf over the diffuse + specular lobes).
// Shared by SampleBsdf (its throughput weight) and the environment-NEE MIS weight so the two never drift: a
// mismatched pdf across the two strategies would bias the reference. Same lobe-selection logic as SampleBsdf.
float BsdfPdf(Hit h, float3 Nr, float3 V, float3 L)
{
	const float NoL = dot(h.N, L);
	const float NoV = dot(h.N, V);
	if (NoL <= 0.0 || NoV <= 0.0)
	{
		return 0.0;
	}
	const float3 f0 = lerp(float3(0.04, 0.04, 0.04), h.albedo, h.metallic);
	const float3 diffAlbedo = h.albedo * (1.0 - h.metallic);
	const float wDiff = dot(diffAlbedo, float3(0.2126, 0.7152, 0.0722));
	const float wSpec = dot(f0, float3(0.2126, 0.7152, 0.0722));
	float pSpec = clamp(wSpec / max(wDiff + wSpec, 1e-4), 0.1, 0.9);
	const float pDiff = 1.0 - pSpec;
	const float a = h.roughness * h.roughness;
	const float3 H = normalize(V + L);
	const float NoH = saturate(dot(Nr, H));
	const float VoH = saturate(dot(V, H));
	const float pdfDiff = NoL * INV_PI;
	const float pdfSpec = (VoH > 0.0) ? (D_GGX(NoH, a) * NoH / (4.0 * VoH)) : 0.0;
	return pDiff * pdfDiff + pSpec * pdfSpec;
}

// Solid-angle pdf of the environment sampler (cosine-hemisphere about the shading normal): NoL / PI.
float EnvPdf(float3 N, float3 L)
{
	return max(dot(N, L), 0.0) * INV_PI;
}

float3 SampleCosineHemisphere(float3 n, float u1, float u2)
{
	const float r = sqrt(u1);
	const float phi = 2.0 * PI * u2;
	const float3 local = float3(r * cos(phi), r * sin(phi), sqrt(max(0.0, 1.0 - u1)));
	return normalize(ToWorld(local, n));
}

// Importance-sample the BSDF: pick diffuse or specular lobe, return the new direction, the throughput weight
// = brdf * NoL / pdf, and the solid-angle pdf (for env-NEE MIS on the next miss). Returns false to terminate.
bool SampleBsdf(Hit h, float3 V, inout Rng rng, out float3 L, out float3 weight, out float pdf)
{
	pdf = 0.0;
	L = float3(0.0, 0.0, 0.0);
	weight = float3(0.0, 0.0, 0.0);
	const float NoV = dot(h.N, V);
	if (NoV <= 0.0)
	{
		return false;
	}

	const float3 f0 = lerp(float3(0.04, 0.04, 0.04), h.albedo, h.metallic);
	const float3 diffAlbedo = h.albedo * (1.0 - h.metallic);
	// Lobe-selection probability from luminance so the split matches each lobe's contribution.
	const float wDiff = dot(diffAlbedo, float3(0.2126, 0.7152, 0.0722));
	const float wSpec = dot(f0, float3(0.2126, 0.7152, 0.0722));
	float pSpec = wSpec / max(wDiff + wSpec, 1e-4);
	pSpec = clamp(pSpec, 0.1, 0.9); // keep both lobes sampled so neither is starved
	const float pDiff = 1.0 - pSpec;

	const float a = h.roughness * h.roughness;
	const float3 Nr = SpecularNormal(h, V);

	// Pick a lobe and sample a direction from it. The WEIGHT is computed once below from the mixture pdf, so
	// both lobes' pdfs count regardless of which lobe generated L (correct one-sample MIS).
	if (Next1(rng, PT_SLOT_LOBE) < pDiff)
	{
		// Cosine-weighted diffuse hemisphere.
		const float2 u = Next2(rng, PT_SLOT_BSDF);
		const float u1 = u.x;
		const float u2 = u.y;
		const float r = sqrt(u1);
		const float phi = 2.0 * PI * u2;
		const float3 local = float3(r * cos(phi), r * sin(phi), sqrt(max(0.0, 1.0 - u1)));
		L = normalize(ToWorld(local, h.N));
	}
	else
	{
		// GGX NDF sample of the half-vector, reflect V about it.
		const float2 u = Next2(rng, PT_SLOT_BSDF);
		const float u1 = u.x;
		const float u2 = u.y;
		const float phi = 2.0 * PI * u1;
		const float cosT = sqrt((1.0 - u2) / max(1.0 + (a * a - 1.0) * u2, 1e-8));
		const float sinT = sqrt(max(0.0, 1.0 - cosT * cosT));
		const float3 Hlocal = float3(sinT * cos(phi), sinT * sin(phi), cosT);
		const float3 H = normalize(ToWorld(Hlocal, Nr));
		L = reflect(-V, H);
	}

	const float NoL = dot(h.N, L);
	if (NoL <= 0.0)
	{
		return false;
	}

	// One-sample MIS (balance heuristic) across the two lobes: L may have come from either, so weight the FULL
	// BSDF by the MIXTURE pdf p(L) = pDiff * pdf_diffuse(L) + pSpec * pdf_specular(L). Dividing by only the
	// sampled lobe's pdf (the previous version) over-weighted and produced fireflies.
	const float mixPdf = BsdfPdf(h, Nr, V, L);
	if (mixPdf <= 1e-8)
	{
		return false;
	}
	pdf = mixPdf;
	weight = EvalBsdf(h, Nr, V, L) / mixPdf;
	// Path regularization: bound the per-bounce throughput multiplier so a grazing/low-pdf near-mirror bounce
	// can't concentrate weight into a fixed hot pixel that never converges. 0 = off (unbiased). Preserves
	// reflection sharpness (unlike roughness regularization); small bias only on the rare exploding paths.
	if (MaxBounceWeight > 0.0)
	{
		weight = min(weight, float3(MaxBounceWeight, MaxBounceWeight, MaxBounceWeight));
	}
	return true;
}

// -------- Emissive-triangle NEE (#154). The list is built on the CPU (EmissiveLightList.hpp, 64-byte records,
// world-space triangles with a normalised CDF over area * emissive luminance); offsets below are its contract.
struct EmissiveTri
{
	float3 p0;
	float3 p1;
	float3 p2;
	uint instance;
	uint prim;
	float cdf;
	float pmf;
	float area;
};

EmissiveTri LoadEmissiveTri(uint i)
{
	const uint64_t base = ((uint64_t(EmissiveAddrHi) << 32) | uint64_t(EmissiveAddrLo)) + uint64_t(i) * 64ull;
	EmissiveTri t;
	t.p0 = float3(vk::RawBufferLoad<float>(base + 0, 4), vk::RawBufferLoad<float>(base + 4, 4), vk::RawBufferLoad<float>(base + 8, 4));
	t.instance = vk::RawBufferLoad<uint>(base + 12, 4);
	t.p1 = float3(vk::RawBufferLoad<float>(base + 16, 4), vk::RawBufferLoad<float>(base + 20, 4), vk::RawBufferLoad<float>(base + 24, 4));
	t.prim = vk::RawBufferLoad<uint>(base + 28, 4);
	t.p2 = float3(vk::RawBufferLoad<float>(base + 32, 4), vk::RawBufferLoad<float>(base + 36, 4), vk::RawBufferLoad<float>(base + 40, 4));
	t.cdf = vk::RawBufferLoad<float>(base + 44, 4);
	t.pmf = vk::RawBufferLoad<float>(base + 48, 4);
	t.area = vk::RawBufferLoad<float>(base + 52, 4);
	return t;
}

// First entry whose inclusive CDF exceeds u (EmissiveLightMath::PickFromCdf).
uint PickEmissiveTri(float u)
{
	uint lo = 0u;
	uint hi = EmissiveCount - 1u;
	while (lo < hi)
	{
		const uint mid = (lo + hi) >> 1u;
		if (vk::RawBufferLoad<float>(((uint64_t(EmissiveAddrHi) << 32) | uint64_t(EmissiveAddrLo)) + uint64_t(mid) * 64ull + 44ull, 4) > u)
		{
			hi = mid;
		}
		else
		{
			lo = mid + 1u;
		}
	}
	return lo;
}

// Emitted radiance at barycentric weights b (for index order i0, i1, i2) of triangle `prim`.
float3 EmissiveAt(GeoRecord rec, uint prim, float3 b)
{
	float3 e = rec.Emissive;
	if (rec.EmissiveTextureIndex != 0)
	{
		const uint64_t idxBase = rec.IndexAddress + uint64_t(prim) * 12ull;
		const float2 uv = b.x * LoadVertexUV(rec.VertexAddress, vk::RawBufferLoad<uint>(idxBase + 0, 4)) +
		                  b.y * LoadVertexUV(rec.VertexAddress, vk::RawBufferLoad<uint>(idxBase + 4, 4)) +
		                  b.z * LoadVertexUV(rec.VertexAddress, vk::RawBufferLoad<uint>(idxBase + 8, 4));
		e *= Textures[NonUniformResourceIndex(rec.EmissiveTextureIndex)].SampleLevel(LinearSampler, uv, 0).rgb;
	}
	return e;
}

// Solid-angle pdf of picking and sampling a point of list entry `tri` as seen from distance d at cosine cosL.
float EmissivePdfSolidAngle(EmissiveTri t, float distSq, float cosL)
{
	if (t.area <= 0.0 || cosL < 1e-6)
	{
		return 0.0;
	}
	return (t.pmf / t.area) * distSq / cosL;
}

// One emissive sample with the balance-heuristic weight against BSDF sampling. Emission is two-sided, like the
// BSDF-continuation gather. Visibility is a hard occlusion test, matching the BSDF strategy (no ShadowStrength).
float3 EmissiveNeeSample(Hit h, float3 V, inout Rng rng, uint64_t tableAddr)
{
	const uint idx = PickEmissiveTri(Next1(rng, PT_SLOT_EMISSIVE_PICK));
	const float2 u = Next2(rng, PT_SLOT_EMISSIVE_TRI);
	const EmissiveTri t = LoadEmissiveTri(idx);
	if (t.pmf <= 0.0 || t.area <= 0.0)
	{
		return float3(0.0, 0.0, 0.0);
	}
	// PBRT-v4 SampleUniformTriangle (EmissiveLightMath::SampleTriangleUniform).
	float b0;
	float b1;
	if (u.x < u.y)
	{
		b0 = u.x * 0.5;
		b1 = u.y - b0;
	}
	else
	{
		b1 = u.y * 0.5;
		b0 = u.x - b1;
	}
	const float3 b = float3(b0, b1, 1.0 - b0 - b1);
	const float3 p = b.x * t.p0 + b.y * t.p1 + b.z * t.p2;
	// Aim from the OFFSET origin (EmissiveLightMath::ShadowSegmentTo). A direction and length measured from h.pos
	// but traced from the offset origin overshoot p, so a grazing ray hits the emitter it is sampling (#629).
	const float3 o = OffsetRay(h.pos, h.Ng);
	const float3 d = p - o;
	const float distSq = dot(d, d);
	if (distSq < 1e-8)
	{
		return float3(0.0, 0.0, 0.0);
	}
	const float dist = sqrt(distSq);
	const float3 L = d / dist;
	if (dot(h.N, L) <= 0.0)
	{
		return float3(0.0, 0.0, 0.0);
	}
	const float3 Nl = normalize(cross(t.p1 - t.p0, t.p2 - t.p0));
	const float pdfL = EmissivePdfSolidAngle(t, distSq, abs(dot(Nl, L)));
	if (pdfL <= 0.0)
	{
		return float3(0.0, 0.0, 0.0);
	}
	uint i;
	uint pr;
	float2 bb;
	float tt;
	if (TraceClosest(o, L, max(dist - max(1e-3, dist * 1e-5), 0.0), tableAddr, i, pr, bb, tt))
	{
		return float3(0.0, 0.0, 0.0);
	}
	const float3 Le = EmissiveAt(LoadGeoRecord(tableAddr, t.instance), t.prim, b);
	const float3 Nr = SpecularNormal(h, V);
	const float pdfB = BsdfPdf(h, Nr, V, L);
	const float w = pdfL / max(pdfL + pdfB, 1e-8);
	return EvalBsdf(h, Nr, V, L) * Le * (w / pdfL) * TerminatorG(h.Ng, h.N, L);
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
	if (id.x >= OutSize.x || id.y >= OutSize.y)
	{
		return;
	}

	const uint64_t tableAddr = GeoTableAddress();
	const uint bounces = max(MaxBounces, 1u);
	const uint spp = max(SamplesPerFrame, 1u);
	const float3 toSun = (LightCount > 0) ? normalize(-SunDirection) : float3(0, 0, 0);
	const float3 sunRad = SunColor * SunIntensity;

	float3 mean = (Reset != 0u) ? float3(0, 0, 0) : AccumOut[id.xy].rgb;
	uint globalIdx = BaseSampleCount;

	for (uint s = 0; s < spp; ++s)
	{
		Rng rng = SeedRng(id.xy, globalIdx);

		// Primary ray with per-sample sub-pixel jitter (box filter AA).
		const float2 jitter = (rng.mode == 0u) ? Next2(rng, 0u) : PtSample2D(rng.index, 0u, rng.pixelSeed);
		const float2 uv = (float2(id.xy) + jitter) / float2(OutSize);
		const float2 ndc = uv * 2.0 - 1.0;
		float4 farH = mul(float4(ndc, 1.0, 1.0), InvViewProj);
		const float3 farW = farH.xyz / farH.w;
		float3 origin = CameraPosition;
		float3 dir = normalize(farW - CameraPosition);

		float3 radiance = float3(0, 0, 0);
		float3 throughput = float3(1, 1, 1);
		// For environment-NEE MIS: the pdf + shading normal of the previous BSDF-sampled continuation, so a sky
		// hit can be weighted against the env-sampling strategy. -1 = no previous BSDF sample (primary ray).
		float lastBsdfPdf = -1.0;
		float3 lastNs = float3(0, 0, 0);

		for (uint bounce = 0; bounce < bounces; ++bounce)
		{
			rng.bounce = bounce;
			uint instId; uint prim; float2 bary; float tHit;
			if (!TraceClosest(origin, dir, 1e30, tableAddr, instId, prim, bary, tHit))
			{
				// Miss: analytic sky WITHOUT the sun disk (the sun is NEE'd). This is the environment light.
				const float3 skyR = EvaluateSky(dir, SkyZenithColor, SkyHorizonColor, GroundColor, float3(0, 0, 0), float3(0, 0, 0));
				// MIS: if env-NEE is on and this ray came from a BSDF sample, the env-sampling strategy could also
				// have picked this direction, so weight the BSDF-strategy sky by the balance heuristic (the env-NEE
				// site added the complementary weight). Primary-ray miss keeps full weight (no competing strategy).
				float wB = 1.0;
				if (EnvNee != 0u && lastBsdfPdf >= 0.0)
				{
					const float pEnv = EnvPdf(lastNs, dir);
					wB = lastBsdfPdf / max(lastBsdfPdf + pEnv, 1e-8);
				}
				radiance += throughput * skyR * wB;
				break;
			}

			const float3 hitPos = origin + dir * tHit;
			const Hit h = ResolvePbrHit(tableAddr, instId, prim, bary, dir, hitPos);
			const float3 V = -dir;

			// Emissive surface. With emissive NEE on, a BSDF-sampled hit on a listed emitter is weighted against the
			// light-sampling strategy (EmissiveNeeSample adds the complementary weight); camera rays keep full weight.
			float emissiveW = 1.0;
			if (EmissiveNee != 0u && EmissiveCount > 0u && lastBsdfPdf >= 0.0 && any(h.emissive > 0.0))
			{
				const GeoRecord hitRec = LoadGeoRecord(tableAddr, instId);
				if (hitRec.EmissiveFirstTriangle != 0u)
				{
					const EmissiveTri et = LoadEmissiveTri(hitRec.EmissiveFirstTriangle - 1u + prim);
					const float pdfL = EmissivePdfSolidAngle(et, tHit * tHit, abs(dot(h.Ng, dir)));
					emissiveW = lastBsdfPdf / max(lastBsdfPdf + pdfL, 1e-8);
				}
			}
			radiance += throughput * h.emissive * emissiveW;

			if (EmissiveNee != 0u && EmissiveCount > 0u)
			{
				radiance += throughput * EmissiveNeeSample(h, V, rng, tableAddr);
			}

			// NEE to the sun as a FINITE disk light: sample a direction within its angular cone (uniform), so the
			// reflected sun on smooth surfaces is a converging soft highlight instead of a single infinite hot
			// pixel (the delta-light "bright stuck dot"). Unbiased: with uniform cone sampling the L_sun/solid-
			// angle and pdf cancel, so the per-sample estimator is EvalBsdf(jittered L) * irradiance — identical
			// to the delta result in expectation for diffuse, but soft (and converging) for specular. Also yields
			// soft sun shadows for free (the shadow ray follows the jittered L), matching the RT soft path.
			if (LightCount > 0)
			{
				const float2 su = Next2(rng, PT_SLOT_SUN);
				const float su1 = su.x;
				const float su2 = su.y;
				const float3 L = SampleCone(toSun, SunCosThetaMax, su1, su2);
				const float ndl = dot(h.N, L);
				if (ndl > 0.0)
				{
					const float vis = RTShadow(h.pos, h.Ng, L, 1e30, tableAddr);
					radiance += throughput * EvalBsdf(h, SpecularNormal(h, V), V, L) * sunRad * vis * TerminatorG(h.Ng, h.N, L);
				}
			}

			// NEE to point lights: sample each, inverse-square + range falloff, shadow ray to the light.
			const uint pc = min(PointCount, MAX_PT_POINT_LIGHTS);
			for (uint pli = 0; pli < pc; ++pli)
			{
				const float4 p0 = PointLights[pli * 2u];
				const float4 p1 = PointLights[pli * 2u + 1u];
				const float3 lightPos = p0.xyz;
				const float range = p0.w;
				const float3 d = lightPos - h.pos;
				const float dist = length(d);
				if (dist < 1e-4 || (range > 0.0 && dist > range))
				{
					continue;
				}
				// Finite light size: sample within the cone the light's sphere subtends, so its reflection on
				// smooth surfaces is a converging soft highlight, not a delta hot pixel. radius 0 => delta.
				const float3 toL = d / dist;
				const float2 pu = Next2(rng, PT_SLOT_POINT + pli);
				const float3 L = SampleCone(toL, LightConeCos(LightSourceRadius, dist), pu.x, pu.y);
				if (dot(h.N, L) <= 0.0)
				{
					continue;
				}
				const float vis = RTShadow(h.pos, h.Ng, L, dist, tableAddr);
				const float atten = PositionalAttenuation(dist, range);
				radiance += throughput * EvalBsdf(h, SpecularNormal(h, V), V, L) * p1.xyz * p1.w * atten * vis * TerminatorG(h.Ng, h.N, L);
			}

			// NEE to spot lights: point-light NEE plus the cone falloff (smoothstep between cosOuter/cosInner).
			const uint sc = min(SpotCount, MAX_PT_SPOT_LIGHTS);
			for (uint sli = 0; sli < sc; ++sli)
			{
				const float4 s0 = SpotLights[sli * 4u];
				const float4 s1 = SpotLights[sli * 4u + 1u];
				const float4 s2 = SpotLights[sli * 4u + 2u];
				const float cosOuter = SpotLights[sli * 4u + 3u].x;
				const float3 lightPos = s0.xyz;
				const float range = s0.w;
				const float3 spotDir = s2.xyz; // direction the spot points (world)
				const float cosInner = s2.w;
				const float3 d = lightPos - h.pos;
				const float dist = length(d);
				if (dist < 1e-4 || (range > 0.0 && dist > range))
				{
					continue;
				}
				const float3 toL = d / dist;
				// Spot cone falloff on the CENTER direction (stable); the BRDF/shadow use the finite-size sample.
				const float cd = dot(normalize(spotDir), -toL);
				const float cone = smoothstep(cosOuter, cosInner, cd);
				if (cone <= 0.0)
				{
					continue;
				}
				const float2 pu = Next2(rng, PT_SLOT_SPOT + sli);
				const float3 L = SampleCone(toL, LightConeCos(LightSourceRadius, dist), pu.x, pu.y);
				if (dot(h.N, L) <= 0.0)
				{
					continue;
				}
				const float vis = RTShadow(h.pos, h.Ng, L, dist, tableAddr);
				const float atten = PositionalAttenuation(dist, range) * cone;
				radiance += throughput * EvalBsdf(h, SpecularNormal(h, V), V, L) * s1.xyz * s1.w * atten * vis * TerminatorG(h.Ng, h.N, L);
			}

			// Environment (sky) NEE with MIS. Sample a cosine-hemisphere direction about the shading normal,
			// evaluate the analytic sky, shadow-ray for visibility, and weight against BSDF sampling by the balance
			// heuristic. Cuts sky-lit variance (esp. on glossy) vs relying only on the continuation ray happening to
			// point at bright unoccluded sky. Unbiased: the BSDF-continuation sky hit on miss is down-weighted by
			// the complementary weight, so the two strategies partition the sky contribution (wA + wB = 1).
			if (EnvNee != 0u)
			{
				const float2 eu = Next2(rng, PT_SLOT_ENV);
				const float3 Lenv = SampleCosineHemisphere(h.N, eu.x, eu.y);
				const float pEnv = EnvPdf(h.N, Lenv);
				if (pEnv > 1e-6)
				{
					const float3 Nr = SpecularNormal(h, V);
					const float pB = BsdfPdf(h, Nr, V, Lenv);
					const float wA = pEnv / max(pEnv + pB, 1e-8);
					const float vis = RTShadow(h.pos, h.Ng, Lenv, 1e30, tableAddr);
					const float3 skyR = EvaluateSky(Lenv, SkyZenithColor, SkyHorizonColor, GroundColor, float3(0, 0, 0), float3(0, 0, 0));
					radiance += throughput * (EvalBsdf(h, Nr, V, Lenv) / pEnv) * skyR * vis * wA;
				}
			}

			// BSDF-sampled continuation (indirect: GI / reflections / AO all emerge here).
			float3 newDir;
			float3 weight;
			float bsdfPdf;
			if (!SampleBsdf(h, V, rng, newDir, weight, bsdfPdf))
			{
				break;
			}
			throughput *= weight;

			// Russian roulette after a few bounces.
			if (bounce >= 3u)
			{
				const float p = clamp(max(throughput.r, max(throughput.g, throughput.b)), 0.05, 1.0);
				if (Next1(rng, PT_SLOT_RR) > p)
				{
					break;
				}
				throughput /= p;
			}

			lastBsdfPdf = bsdfPdf; // for the next iteration's env-NEE MIS on a sky miss
			lastNs = h.N;
			origin = OffsetRay(h.pos, h.Ng); // scale-aware offset (no self-intersection on large scenes)
			dir = newDir;
		}

		// Progressive running mean so the buffer is directly displayable (no divide pass).
		radiance = max(radiance, float3(0.0, 0.0, 0.0)); // drop negatives from degenerate samples
		if (any(isnan(radiance)) || any(isinf(radiance)))
		{
			radiance = float3(0.0, 0.0, 0.0);
		}
		// Firefly clamp (render.pathtrace.clamp): cap each sample's radiance so a rare bright path can't leave a
		// slow-to-average dot. Trades a little bias in genuine highlights for far cleaner convergence; 0 = off.
		if (FireflyClamp > 0.0)
		{
			radiance = min(radiance, float3(FireflyClamp, FireflyClamp, FireflyClamp));
		}
		mean += (radiance - mean) / float(globalIdx + 1u);
		globalIdx += 1u;
	}

	AccumOut[id.xy] = float4(mean, 1.0);
}
