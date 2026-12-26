#include "ViewportDisplaySystem.hpp"

#include "Snowstorm/Assets/AssetManagerSingleton.hpp"
#include "Snowstorm/Components/CameraComponent.hpp"
#include "Snowstorm/Components/CameraControllerRuntimeComponent.hpp"
#include "Snowstorm/Components/CameraRuntimeComponent.hpp"
#include "Snowstorm/Components/CameraTargetComponent.hpp"
#include "Snowstorm/Components/MeshComponent.hpp"
#include "Snowstorm/Components/RenderTargetComponent.hpp"
#include "Snowstorm/Components/TransformComponent.hpp"
#include "Snowstorm/Components/ViewportComponent.hpp"
#include "Snowstorm/Components/ViewportInteractionComponent.hpp"
#include "Snowstorm/Components/IDComponent.hpp"
#include "Snowstorm/Core/EngineCVars.hpp"
#include "Snowstorm/Core/KeyCodes.hpp"
#include "Snowstorm/Input/InputStateSingleton.hpp"
#include "Snowstorm/Lighting/LightingComponents.hpp"
#include "Snowstorm/Math/Bounds.hpp"
#include "Snowstorm/Math/EulerContinuity.hpp"
#include "Snowstorm/Math/Picking.hpp"
#include "Snowstorm/Project/Project.hpp"
#include "Snowstorm/Render/CameraPixelPerfect.hpp"
#include "Snowstorm/Render/RendererService.hpp"
#include "Snowstorm/Render/SceneBounds.hpp"
#include "Snowstorm/Render/Texture.hpp"
#include "Snowstorm/Systems/TlasInstanceMapSingleton.hpp"
#include "Snowstorm/Utility/EnginePaths.hpp"
#include "Singletons/EditorCommands.hpp"
#include "Singletons/EditorHistorySingleton.hpp"
#include "Singletons/EditorNotificationsSingleton.hpp"
#include "Singletons/EditorSelectionSingleton.hpp"
#include "Singletons/StandalonePlay.hpp"
#include "Snowstorm/World/SceneSerializer.hpp"
#include "Snowstorm/World/SimulationStateSingleton.hpp"
#include "Service/EditorTheme.hpp"

#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>
#define GLM_ENABLE_EXPERIMENTAL
#include <glm/gtx/euler_angles.hpp>
#include <glm/gtx/matrix_decompose.hpp>

#include <glm/geometric.hpp>

#include <imgui.h>
#include <ImGuizmo.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <limits>
#include <optional>

namespace Snowstorm
{
	namespace
	{
		// Constant screen radius (px) of a light's billboard icon -- the little disc drawn at the light's
		// origin. It's BOTH the visible marker and the click hitbox, so "what you see is what you click"
		// (Unreal/Unity icon picking). Drawing and PickEntity share this constant so they never drift.
		constexpr float kLightIconRadiusPx = 9.0f;

		// Find the camera entity rendering into the given viewport, so the gizmo and picking use the same
		// view/projection the scene was rendered with. Delegates to the shared ResolveViewportCamera so it
		// CANNOT disagree with RenderSystem's pick (the two used to hand-roll the same loop separately — a
		// gizmo-vs-render camera desync waiting to happen).
		entt::entity FindViewportCamera(const TrackedRegistry& reg, const entt::entity viewportEntity)
		{
			return ResolveViewportCamera(reg, viewportEntity);
		}

		// The displayed image's rect that the viewport camera's projection covers.
		CameraImageRect ViewportImageRect(const TrackedRegistry& reg, const entt::entity viewportEntity,
		                                  const glm::vec2& shownSize)
		{
			const entt::entity camEntity = FindViewportCamera(reg, viewportEntity);
			if (camEntity == entt::null)
			{
				return {{0.0f, 0.0f}, shownSize};
			}
			return ImageRectOf(reg.Read<CameraComponent>(camEntity), shownSize);
		}

		void Toggle2DView(TrackedRegistry& reg, const entt::entity camEntity)
		{
			if (!reg.any_of<CameraControllerRuntimeComponent>(camEntity))
			{
				reg.emplace<CameraControllerRuntimeComponent>(camEntity);
			}
			auto& rt = reg.Write<CameraControllerRuntimeComponent>(camEntity);
			rt.View2D = !rt.View2D;
		}

		// Pick the light whose billboard ICON is under (px,py): a hit if the click lands within the icon's
		// screen radius of the light's projected origin (Unity/Unreal icon picking). Lights have no mesh to
		// raycast, so this is their only hitbox. Returns entt::null on miss; among candidates, the icon
		// nearest the camera wins. Split out of PickEntity so BOTH the CPU-AABB path and the RT path can run
		// the icon test FIRST — an icon is a screen-space OVERLAY that must beat any mesh under it (otherwise
		// a huge enclosing mesh like the whole Sponza model steals every click).
		entt::entity PickLightIcon(TrackedRegistry& reg, const glm::mat4& viewProj,
		                           const float px, const float py, const float width, const float height)
		{
			entt::entity lightHit = entt::null;
			float bestLightT = std::numeric_limits<float>::max();
			auto tryPickLightAt = [&](const glm::vec3& worldPos, const entt::entity e)
			{
				const glm::vec4 clip = viewProj * glm::vec4(worldPos, 1.0f);
				if (clip.w <= 1e-5f)
				{
					return; // behind camera
				}
				const glm::vec3 ndc = glm::vec3(clip) / clip.w;
				// NDC -> viewport-local pixels (same Y-flip as ScreenPointToRay's inverse). px/py here are
				// already relative to the viewport top-left, so no rect offset is added.
				const float sx = (ndc.x * 0.5f + 0.5f) * width;
				const float sy = (0.5f - ndc.y * 0.5f) * height;
				if (glm::abs(sx - px) > kLightIconRadiusPx || glm::abs(sy - py) > kLightIconRadiusPx)
				{
					return;
				}
				// clip.w is the perspective view-space depth (already computed) — smaller = nearer the camera,
				// so it's the natural nearest-wins tiebreak among overlapping icons. No extra matrix work.
				if (clip.w < bestLightT)
				{
					bestLightT = clip.w;
					lightHit = e;
				}
			};

			for (auto pv = reg.view<const PointLightComponent, const TransformComponent>(); const entt::entity e : pv)
			{
				tryPickLightAt(reg.Read<TransformComponent>(e).Position, e);
			}
			for (auto sv = reg.view<const SpotLightComponent, const TransformComponent>(); const entt::entity e : sv)
			{
				tryPickLightAt(reg.Read<TransformComponent>(e).Position, e);
			}
			for (auto dv = reg.view<const DirectionalLightComponent, const TransformComponent>(); const entt::entity e : dv)
			{
				tryPickLightAt(reg.Read<TransformComponent>(e).Position, e);
			}
			return lightHit;
		}

		// CPU fallback pick (used when RT is off): nearest mesh AABB under (px,py), with a light icon taking
		// precedence over any mesh (see PickLightIcon). Returns entt::null on miss. The AABB test is coarse —
		// a large enclosing box is hit even when no triangle is under the cursor; the RT path (PickEntity's
		// GPU sibling) fixes that when ray tracing is active.
		entt::entity PickEntity(TrackedRegistry& reg, const glm::mat4& viewProj,
		                        const float px, const float py, const float width, const float height)
		{
			if (const entt::entity lightHit = PickLightIcon(reg, viewProj, px, py, width, height); lightHit != entt::null)
			{
				return lightHit; // icon overlay beats geometry
			}

			const Ray ray = ScreenPointToRay(px, py, width, height, viewProj);
			entt::entity hit = entt::null;
			float bestT = std::numeric_limits<float>::max();

			for (auto meshView = reg.view<const MeshComponent, const TransformComponent>();
			     const entt::entity e : meshView)
			{
				const auto& mc = reg.Read<MeshComponent>(e);
				if (!mc.MeshInstance)
				{
					continue; // not yet resolved -> no bounds to test
				}

				const glm::mat4 model = reg.Read<TransformComponent>(e).GetTransformMatrix();
				const AABB worldBox = TransformAABB(mc.MeshInstance->GetBounds().Box, model);

				if (const auto t = RayIntersectsAABB(ray, worldBox); t && *t < bestT)
				{
					bestT = *t;
					hit = e;
				}
			}

			return hit;
		}

		// Project a world point to viewport pixel coordinates via the camera's ViewProjection. Returns false
		// when the point is at/behind the camera plane (w <= 0), where the perspective divide is invalid and
		// the projected position would flip -- callers skip drawing rather than draw a garbage line.
		bool WorldToScreen(const glm::vec3& world, const glm::mat4& viewProj,
		                   const ImVec2& rectMin, const ImVec2& rectSize, ImVec2& outPx)
		{
			const glm::vec4 clip = viewProj * glm::vec4(world, 1.0f);
			if (clip.w <= 1e-5f)
			{
				return false;
			}
			const glm::vec3 ndc = glm::vec3(clip) / clip.w; // [-1,1]
			// NDC -> viewport pixels. This is the exact inverse of ScreenPointToRay's pixel->NDC mapping
			// (Picking.hpp), which is the proven convention: X maps straight through, Y is FLIPPED because
			// ImGui screen space grows downward while NDC +Y is up. (Earlier this omitted the flip, which
			// mirrored every gizmo vertically about the viewport center -- cone in the wrong place, drag up
			// moving it down.)
			outPx.x = rectMin.x + (ndc.x * 0.5f + 0.5f) * rectSize.x;
			outPx.y = rectMin.y + (0.5f - ndc.y * 0.5f) * rectSize.y;
			return true;
		}

		// Draw a closed polyline ring of `segments` points, centered at `center`, spanning the plane defined
		// by orthonormal `axisA`/`axisB` scaled by `radius`. Points that fail to project (behind camera) break
		// the ring rather than connecting across the screen. Shared by the point-light sphere and spot cap.
		void DrawWorldRing(ImDrawList* dl, const glm::vec3& center, const glm::vec3& axisA, const glm::vec3& axisB,
		                   float radius, const glm::mat4& viewProj, const ImVec2& rectMin, const ImVec2& rectSize,
		                   ImU32 color, int segments = 32)
		{
			ImVec2 prev{};
			bool prevOk = false;
			for (int k = 0; k <= segments; ++k)
			{
				const float a = (static_cast<float>(k) / static_cast<float>(segments)) * 2.0f * 3.14159265f;
				const glm::vec3 p = center + (axisA * std::cos(a) + axisB * std::sin(a)) * radius;
				ImVec2 px{};
				const bool ok = WorldToScreen(p, viewProj, rectMin, rectSize, px);
				if (ok && prevOk)
				{
					dl->AddLine(prev, px, color, 1.5f);
				}
				prev = px;
				prevOk = ok;
			}
		}

		// Pack a light color (+ selection highlight) into an ImU32. Selected lights draw at full alpha and a
		// touch brighter; unselected are dimmer so the viewport isn't noisy with many lights.
		ImU32 LightGizmoColor(const glm::vec3& c, bool selected)
		{
			const float boost = selected ? 1.0f : 0.65f;
			const ImVec4 col{std::min(c.r * boost + (selected ? 0.15f : 0.0f), 1.0f),
			                 std::min(c.g * boost + (selected ? 0.15f : 0.0f), 1.0f),
			                 std::min(c.b * boost + (selected ? 0.15f : 0.0f), 1.0f),
			                 selected ? 1.0f : 0.75f};
			return ImGui::GetColorU32(col);
		}

		enum class LightIconKind
		{
			Point,       // omnidirectional dot
			Spot,        // cone symbol (triangle)
			Directional, // sun (radiating rays)
		};

		// Editor icon atlas (Scripts/gen-editor-icons.py): four 64x64 cells in a row, white glyph with a dark
		// outline so it can be tinted by the light color. Cell index follows LightIconKind.
		constexpr float kIconAtlasCells = 4.0f;
		// The 64px cell's glyph is inset, so the quad is larger than the pick radius to fill the old disc.
		constexpr float kIconQuadScale = 1.4f;

		// Draw the billboard icon (a constant-screen-size filled disc + dark outline) at a light's projected
		// origin, with a small dark glyph on top that differs per light type so you can tell types apart at a
		// glance. The disc is the always-visible marker AND the click hitbox (PickEntity uses the same radius),
		// so the icon IS the hitbox. Dark glyph/outline reads on both light and dark backgrounds.
		void DrawLightIcon(ImDrawList* dl, const glm::vec3& worldPos, const glm::mat4& viewProj,
		                   const ImVec2& rectMin, const ImVec2& rectSize, ImU32 color, LightIconKind kind,
		                   const uint64_t atlas)
		{
			ImVec2 c{};
			if (!WorldToScreen(worldPos, viewProj, rectMin, rectSize, c))
			{
				return; // behind camera
			}
			if (atlas != 0)
			{
				const float h = kLightIconRadiusPx * kIconQuadScale;
				const float u0 = static_cast<float>(kind) / kIconAtlasCells;
				dl->AddImage(static_cast<ImTextureID>(atlas), ImVec2(c.x - h, c.y - h), ImVec2(c.x + h, c.y + h),
				             ImVec2(u0, 0.0f), ImVec2(u0 + 1.0f / kIconAtlasCells, 1.0f), color);
				return;
			}
			const ImU32 dark = ImGui::GetColorU32(ImVec4(0, 0, 0, 0.85f));
			dl->AddCircleFilled(c, kLightIconRadiusPx, color, 16);
			dl->AddCircle(c, kLightIconRadiusPx, dark, 16, 1.5f);

			const float r = kLightIconRadiusPx;
			switch (kind)
			{
			case LightIconKind::Point:
				// A small solid dot in the center -> "radiates from a point".
				dl->AddCircleFilled(c, r * 0.32f, dark, 12);
				break;
			case LightIconKind::Spot:
				// A downward triangle (cone symbol).
				dl->AddTriangleFilled(ImVec2(c.x - r * 0.5f, c.y - r * 0.4f),
				                      ImVec2(c.x + r * 0.5f, c.y - r * 0.4f),
				                      ImVec2(c.x, c.y + r * 0.55f), dark);
				break;
			case LightIconKind::Directional:
				// Four short rays past the disc edge (sun), on the diagonals so they don't hide the outline.
				for (int k = 0; k < 4; ++k)
				{
					const float a = 0.785398f + static_cast<float>(k) * 1.5707964f; // 45deg + k*90deg
					const ImVec2 d{std::cos(a), std::sin(a)};
					dl->AddLine(ImVec2(c.x + d.x * r * 1.1f, c.y + d.y * r * 1.1f),
					            ImVec2(c.x + d.x * r * 1.7f, c.y + d.y * r * 1.7f), color, 1.5f);
				}
				break;
			}
		}

		// Draw one spot-light cone wireframe at a given half-angle: the base ring at Range, plus four edge
		// lines from the apex to the rim. Used twice per selected spot -- once for the OUTER angle (where the
		// light fully cuts off) and once for the INNER angle (where falloff begins), matching how Unreal/Unity
		// show both cones. right/up span the base plane; dir is the spot's forward axis.
		void DrawSpotCone(ImDrawList* dl, const glm::vec3& apex, const glm::vec3& dir, const glm::vec3& right,
		                  const glm::vec3& up, float range, float halfAngleRad, const glm::mat4& viewProj,
		                  const ImVec2& rectMin, const ImVec2& rectSize, ImU32 color)
		{
			const glm::vec3 baseCenter = apex + dir * range;
			const float baseRadius = range * std::tan(halfAngleRad);

			DrawWorldRing(dl, baseCenter, right, up, baseRadius, viewProj, rectMin, rectSize, color);

			ImVec2 apexPx{};
			if (!WorldToScreen(apex, viewProj, rectMin, rectSize, apexPx))
			{
				return;
			}
			for (int k = 0; k < 4; ++k)
			{
				const float a = (static_cast<float>(k) / 4.0f) * 2.0f * 3.14159265f;
				const glm::vec3 rim = baseCenter + (right * std::cos(a) + up * std::sin(a)) * baseRadius;
				ImVec2 rimPx{};
				if (WorldToScreen(rim, viewProj, rectMin, rectSize, rimPx))
				{
					dl->AddLine(apexPx, rimPx, color, 1.5f);
				}
			}
		}

		// Draw editor gizmos for every point/spot light. The billboard ICON is always drawn (it's the
		// always-visible locator + click target). The range WIREFRAME (point = three orthogonal rings; spot =
		// cone: base ring + four apex->rim edges) is drawn ONLY for the selected light -- this is how Unreal/
		// Unity/Godot do it: drawing every light's range shape at once turns the viewport into spaghetti, so
		// the shape is contextual detail for the thing you're editing. Position/direction come from the entity
		// transform, the same source LightingSystem gathers from, so the gizmo matches what's actually lit.
		void DrawLightGizmos(TrackedRegistry& reg, const glm::mat4& viewProj, const ImVec2& rectMin,
		                     const ImVec2& rectSize, const Entity selected, const uint64_t iconAtlas)
		{
			ImDrawList* dl = ImGui::GetWindowDrawList();
			const entt::entity selectedHandle = selected ? selected.Handle() : entt::null;

			constexpr glm::vec3 kX{1, 0, 0}, kY{0, 1, 0}, kZ{0, 0, 1};

			for (auto view = reg.view<const PointLightComponent, const TransformComponent>();
			     const entt::entity e : view)
			{
				const auto& light = reg.Read<PointLightComponent>(e);
				const glm::vec3 pos = reg.Read<TransformComponent>(e).Position;
				const bool isSelected = e == selectedHandle;
				const ImU32 col = LightGizmoColor(light.Color, isSelected);
				DrawLightIcon(dl, pos, viewProj, rectMin, rectSize, col, LightIconKind::Point, iconAtlas);
				if (isSelected)
				{
					DrawWorldRing(dl, pos, kX, kY, light.Range, viewProj, rectMin, rectSize, col);
					DrawWorldRing(dl, pos, kX, kZ, light.Range, viewProj, rectMin, rectSize, col);
					DrawWorldRing(dl, pos, kY, kZ, light.Range, viewProj, rectMin, rectSize, col);
				}
			}

			for (auto view = reg.view<const SpotLightComponent, const TransformComponent>();
			     const entt::entity e : view)
			{
				const auto& light = reg.Read<SpotLightComponent>(e);
				const auto& transform = reg.Read<TransformComponent>(e);
				const glm::vec3 apex = transform.Position;
				const bool isSelected = e == selectedHandle;
				const ImU32 col = LightGizmoColor(light.Color, isSelected);

				// Icon at the spot's apex (its origin) -- the click target, always drawn.
				DrawLightIcon(dl, apex, viewProj, rectMin, rectSize, col, LightIconKind::Spot, iconAtlas);
				if (!isSelected)
				{
					continue; // cone wireframe only for the selected light
				}

				const glm::mat3 rot = glm::mat3(transform.GetTransformMatrix());
				const glm::vec3 dir = glm::normalize(rot * glm::vec3(0, 0, -1)); // engine forward = -Z
				// Basis spanning the cone's base plane (any two axes orthogonal to dir).
				glm::vec3 up = std::abs(dir.y) > 0.99f ? glm::vec3(1, 0, 0) : glm::vec3(0, 1, 0);
				const glm::vec3 right = glm::normalize(glm::cross(dir, up));
				up = glm::normalize(glm::cross(right, dir));

				const float outer = glm::radians(std::max(light.OuterAngleDeg, light.InnerAngleDeg));
				const float inner = glm::radians(std::min(light.InnerAngleDeg, light.OuterAngleDeg));

				// Outer cone (full cutoff) at full color; inner cone (where falloff begins) dimmer so the two
				// read as distinct -- same as Unreal/Unity spot gizmos showing both angles.
				DrawSpotCone(dl, apex, dir, right, up, light.Range, outer, viewProj, rectMin, rectSize, col);
				const ImU32 innerCol = ImGui::GetColorU32(ImVec4(ImColor(col).Value.x, ImColor(col).Value.y,
				                                                 ImColor(col).Value.z, 0.35f));
				DrawSpotCone(dl, apex, dir, right, up, light.Range, inner, viewProj, rectMin, rectSize, innerCol);
			}

			// Directional lights are positionless in principle, but one placed at a TransformComponent gets a
			// sun icon there for selection/manipulation (Unreal's DirectionalLight actor works the same way --
			// only its rotation matters, but it has a location for the gizmo). Positionless directional lights
			// (no transform) simply get no icon, as before. Selected -> draw an arrow along the light Direction.
			for (auto view = reg.view<const DirectionalLightComponent, const TransformComponent>();
			     const entt::entity e : view)
			{
				const auto& light = reg.Read<DirectionalLightComponent>(e);
				const glm::vec3 pos = reg.Read<TransformComponent>(e).Position;
				const bool isSelected = e == selectedHandle;
				const ImU32 col = LightGizmoColor(light.Color, isSelected);
				DrawLightIcon(dl, pos, viewProj, rectMin, rectSize, col, LightIconKind::Directional, iconAtlas);

				if (isSelected && glm::length(light.Direction) > 1e-4f)
				{
					const glm::vec3 dir = glm::normalize(light.Direction);
					ImVec2 a{}, b{};
					if (WorldToScreen(pos, viewProj, rectMin, rectSize, a) &&
					    WorldToScreen(pos + dir * 2.0f, viewProj, rectMin, rectSize, b))
					{
						dl->AddLine(a, b, col, 1.5f);
					}
				}
			}
		}
	}

	uint64_t ViewportDisplaySystem::IconAtlasId()
	{
		if (!m_IconAtlasAttempted)
		{
			m_IconAtlasAttempted = true;
			std::error_code ec;
			const std::filesystem::path path = EngineAssetPath(kIconAtlasPath);
			if (std::filesystem::exists(path, ec))
			{
				if (const Ref<Texture> tex = Texture::Create(path, true))
				{
					m_IconAtlas = TextureView::Create(tex, MakeFullViewDesc(tex->GetDesc()));
				}
			}
			if (!m_IconAtlas)
			{
				SS_CORE_WARN("Editor icon atlas '{}' failed to load; using glyph light icons", kIconAtlasPath);
			}
		}
		return m_IconAtlas ? m_IconAtlas->GetUIID() : 0;
	}

	void ViewportDisplaySystem::Execute(Timestep)
	{
		const auto viewportView = View<ViewportComponent, RenderTargetComponent>();

		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{0, 0});
		ImGui::Begin(EditorTheme::PanelTitle("Viewport").c_str());

		auto& reg = m_World->GetRegistry();
		auto& selection = m_World->GetSingleton<EditorSelectionSingleton>();
		auto& input = m_World->GetSingleton<InputStateSingleton>();
		auto& editorState = m_World->GetSingleton<SimulationStateSingleton>();

		// Default to inactive each frame; the gizmo block below sets it true while dragging. Resetting here
		// (not only in that block) means a `continue` that skips the block can't leave it stuck true.
		selection.GizmoActive = false;

		// Escape clears the selection (and thus the gizmo, which only draws for a selected entity) — the
		// standard editor deselect (Unity/Unreal/Godot). Gated on !WantTextInput so pressing Esc while
		// typing in the console/a field just cancels the field (ImGui handles that) instead of deselecting.
		if (selection.Selected && input.PressedThisFrame.test(Key::Escape) && !input.EditorKeysBlocked())
		{
			selection.Selected = {};
		}

		// Deferred RT pick result: a GPU click-ray trace requested a frame or two ago has read back. Map
		// the committed TLAS instance index to its entity via the build-order table and apply the selection
		// (0xFFFFFFFF or an out-of-range index = a miss, i.e. clicked empty space -> deselect).
		if (m_PickPending)
		{
			if (const std::optional<uint32_t> idx = ServiceView<RendererService>().TryConsumePickResult())
			{
				const auto& map = m_World->GetSingleton<TlasInstanceMapSingleton>().Instances;
				const entt::entity hit = (*idx != 0xFFFFFFFFu && *idx < map.size()) ? map[*idx] : entt::null;
				const Entity picked{hit, m_World};
				selection.SelectEntity(picked);
				if (picked.IsValid() && m_PickWasDoubleClick)
				{
					FrameCameraOnEntity(*m_World, picked.Handle());
				}
				m_PickPending = false;
			}
		}

		// Capture the viewport content rect now (top-left + width) so the Play toolbar can be drawn as a
		// top-CENTER floating overlay AFTER the image below, without stealing a layout row above it.
		const ImVec2 contentMin = ImGui::GetCursorScreenPos();
		const float contentWidth = ImGui::GetContentRegionAvail().x;

		for (const entt::entity e : viewportView)
		{
			// ---- Interaction flags
			reg.WriteIfChanged<ViewportInteractionComponent>(e, [&](auto& vi) // TODO this one is editor only, and can or can not exist
			                                                 {
				vi.Focused = ImGui::IsWindowFocused();
				vi.Hovered = ImGui::IsWindowHovered();
				// Relative to the camera's image inside the displayed one, whose size is ViewportComponent::Size (the
				// forced resolution included), not the panel. Only tracked while hovered so a parked cursor never
				// dirties the component.
				const CameraImageRect shown = ViewportImageRect(reg, e, reg.Read<ViewportComponent>(e).Size);
				if (vi.Hovered && shown.Size.x > 0.0f && shown.Size.y > 0.0f)
				{
					const ImVec2 origin = ImGui::GetCursorScreenPos();
					const ImVec2 mouse = ImGui::GetIO().MousePos;
					vi.CursorUv = (glm::vec2(mouse.x - origin.x, mouse.y - origin.y) - shown.Offset) / shown.Size;
				} });

			// ---- Viewport size
			// The forced resolution is applied HERE rather than downstream because this write is what the
			// resize system reacts to; overriding after it would fight this one every frame.
			const ImVec2 panelSize = ImGui::GetContentRegionAvail();
			uint32_t panelW = static_cast<uint32_t>(panelSize.x);
			uint32_t panelH = static_cast<uint32_t>(panelSize.y);
			CVars::ApplyForcedResolution(panelW, panelH);
			reg.WriteIfChanged<ViewportComponent>(e, [&](auto& vp)
			                                      { vp.Size = {static_cast<float>(panelW), static_cast<float>(panelH)}; });

			// ---- Draw. Sample the present target's UNORM view (the tonemapped, hardware-sRGB-encoded
			// result), NOT the HDR scene target and NOT the sRGB attachment view. The UNORM view reads the
			// encoded bytes verbatim; the sRGB view would hardware-decode to linear and display too dark.
			// Falls back to nothing until the present sample view exists.
			const auto& rt = reg.Read<RenderTargetComponent>(e);
			if (!rt.PresentSampleView)
			{
				continue;
			}

			const ImVec2 imageStart = ImGui::GetCursorScreenPos(); // top-left of the image in screen space
			const uint64_t textureID = rt.PresentSampleView->GetUIID();
			const auto& vp = reg.Read<ViewportComponent>(e);

			// Compare mode (#43 part 2): draw the upscaled result on the left of a draggable divider and the
			// full-res ground truth on the right. Pure ImGui — two half-image blits via the window draw list,
			// a divider line, and an invisible drag handle. The present images use the {0,1}->{1,0} V-flip
			// (texture V is top-down, clip-space Y is bottom-up); the horizontal split only touches U.
			const bool comparing = CVars::Compare.Get() && rt.GroundTruthPresentSampleView;
			if (comparing)
			{
				const float split = CVars::ClampedCompareSplit();
				const ImVec2 imgMin = imageStart;
				const ImVec2 imgMax = {imageStart.x + vp.Size.x, imageStart.y + vp.Size.y};
				const float splitX = imgMin.x + vp.Size.x * split;
				ImDrawList* dl = ImGui::GetWindowDrawList();

				const ImU32 white = IM_COL32_WHITE;
				// ImTextureID is an integer handle in this ImGui config (GetUIID returns the same uint64_t the
				// single-image ImGui::Image path passes) — so a plain static_cast, not reinterpret_cast.
				const auto asTexID = [](const uint64_t id)
				{ return static_cast<ImTextureID>(id); };
				// Left = upscaled: pixels [minX, splitX], U in [0, split]. V flipped: top=1, bottom=0.
				if (split > 0.0f)
				{
					dl->AddImage(asTexID(textureID),
					             imgMin, {splitX, imgMax.y},
					             ImVec2{0.0f, 1.0f}, ImVec2{split, 0.0f}, white);
				}
				// Right = ground truth: pixels [splitX, maxX], U in [split, 1].
				if (split < 1.0f)
				{
					dl->AddImage(asTexID(rt.GroundTruthPresentSampleView->GetUIID()),
					             {splitX, imgMin.y}, imgMax,
					             ImVec2{split, 1.0f}, ImVec2{1.0f, 0.0f}, white);
				}

				// Divider line + labels.
				dl->AddLine({splitX, imgMin.y}, {splitX, imgMax.y}, IM_COL32(255, 220, 60, 220), 2.0f);
				dl->AddText({imgMin.x + 8.0f, imgMin.y + 6.0f}, IM_COL32(255, 255, 255, 200), "Upscaled");
				const ImVec2 gtLabel = ImGui::CalcTextSize("Ground Truth");
				dl->AddText({imgMax.x - gtLabel.x - 8.0f, imgMin.y + 6.0f}, IM_COL32(255, 255, 255, 200), "Ground Truth");

				// Draggable handle: an invisible button straddling the divider updates compare.split. Placed
				// before the image cursor advance so it wins the hit-test over the gizmo overlay below.
				const float handleHalf = 6.0f;
				ImGui::SetCursorScreenPos({splitX - handleHalf, imgMin.y});
				ImGui::InvisibleButton("##compareSplit", {handleHalf * 2.0f, vp.Size.y});
				if (ImGui::IsItemActive() && vp.Size.x > 0.0f)
				{
					const float newSplit = (ImGui::GetIO().MousePos.x - imgMin.x) / vp.Size.x;
					CVars::CompareSplit.Set(newSplit < 0.0f ? 0.0f : (newSplit > 1.0f ? 1.0f : newSplit));
				}

				// Advance the ImGui cursor over the whole image region so the gizmo/picking overlay that
				// follows lays out against the same rect it always did (the manual draws above don't move it).
				ImGui::SetCursorScreenPos(imageStart);
				ImGui::Dummy(ImVec2{vp.Size.x, vp.Size.y});
			}
			else
			{
				ImGui::Image(textureID, ImVec2{vp.Size.x, vp.Size.y}, ImVec2{0, 1}, ImVec2{1, 0});
			}

			// ---- Gizmo + picking need this viewport's camera matrices.
			const entt::entity camEntity = FindViewportCamera(reg, e);
			if (camEntity == entt::null)
			{
				continue;
			}
			const auto& camRt = reg.Read<CameraRuntimeComponent>(camEntity);
			const CameraImageRect cameraRect = ViewportImageRect(reg, e, vp.Size);
			const ImVec2 rectMin{imageStart.x + cameraRect.Offset.x, imageStart.y + cameraRect.Offset.y};
			const ImVec2 rectSize{cameraRect.Size.x, cameraRect.Size.y};

			// Cycle gizmo operation with W/E/R while the viewport is hovered — but not while ImGui owns the
			// keyboard (e.g. typing in the console / a text field), so those letters don't double as gizmo
			// hotkeys mid-edit.
			if (ImGui::IsWindowHovered() && !input.EditorKeysBlocked())
			{
				if (input.PressedThisFrame.test(Key::W))
					m_GizmoOp = ImGuizmo::TRANSLATE;
				if (input.PressedThisFrame.test(Key::E))
					m_GizmoOp = ImGuizmo::ROTATE;
				if (input.PressedThisFrame.test(Key::R))
					m_GizmoOp = ImGuizmo::SCALE;
				if (input.PressedThisFrame.test(Key::D2))
					Toggle2DView(reg, camEntity);
			}

			ImGuizmo::SetOrthographic(reg.Read<CameraComponent>(camEntity).Projection == CameraComponent::ProjectionType::Orthographic);
			ImGuizmo::SetDrawlist();
			ImGuizmo::SetRect(rectMin.x, rectMin.y, rectSize.x, rectSize.y);

			// Make the gizmo a larger, thicker click target. The defaults draw thin rings that are easy to
			// miss — a near-miss falls through to entity picking and deselects the object (its gizmo then
			// vanishes, reading as "rotation doesn't work"). Bigger radius + thicker rotation rings cut the
			// miss rate.
			ImGuizmo::SetGizmoSizeClipSpace(0.16f); // default 0.1
			ImGuizmo::Style& gizmoStyle = ImGuizmo::GetStyle();
			gizmoStyle.RotationLineThickness = 4.0f;      // default 2
			gizmoStyle.RotationOuterLineThickness = 4.0f; // default 3

			bool usingGizmo = false;
			// Whether a transform gizmo was actually drawn this frame. ImGuizmo::IsOver() is STATELESS across
			// frames -- when Manipulate() isn't called (nothing selected), IsOver() returns its last cached
			// value at the last gizmo's location. Without this guard, after deselecting a light the frozen
			// IsOver()==true over the old spot blocked re-picking that same light until you clicked elsewhere.
			bool gizmoDrawn = false;
			Entity selected = selection.Selected;
			if (selected && selected.HasComponent<TransformComponent>())
			{
				gizmoDrawn = true;
				glm::mat4 model = selected.GetComponent<TransformComponent>().GetTransformMatrix();

				if (ImGuizmo::Manipulate(glm::value_ptr(camRt.View), glm::value_ptr(camRt.Projection),
				                         static_cast<ImGuizmo::OPERATION>(m_GizmoOp), ImGuizmo::WORLD,
				                         glm::value_ptr(model)))
				{
					// Decompose the manipulated matrix back into the TRS component. Euler storage is lossy (two
					// triples per orientation, yaw and roll coupled at pitch +-90 deg), so take the triple nearest the
					// current one: a bare extract flips between equivalents near steep pitch (#73).
					glm::vec3 scale, translation, skew;
					glm::vec4 perspective;
					glm::quat rotation;
					if (glm::decompose(model, scale, rotation, translation, skew, perspective))
					{
						const glm::vec3 previous = selected.GetComponent<TransformComponent>().Rotation;
						const glm::vec3 rotationEuler = NearestEulerYXZ(glm::mat4_cast(rotation), previous);
						selected.PatchComponent<TransformComponent>([&](TransformComponent& t)
						                                            {
							t.Position = translation;
							t.Rotation = rotationEuler;
							t.Scale = scale; });
					}
				}

				usingGizmo = ImGuizmo::IsUsing();

				// One undo step per drag: capture the transform when a drag begins, push a single
				// TransformCommand when it ends. The live edit above is already applied each frame.
				if (usingGizmo && !m_GizmoDragging)
				{
					m_GizmoDragging = true;
					m_DragBefore = selected.GetComponent<TransformComponent>();
				}
				else if (!usingGizmo && m_GizmoDragging)
				{
					m_GizmoDragging = false;
					const TransformComponent after = selected.GetComponent<TransformComponent>();
					auto& history = SingletonView<EditorHistorySingleton>();
					history.Push(CreateRef<TransformCommand>(
					    selected.GetComponent<IDComponent>().Id, m_DragBefore, after));
				}
			}
			else if (m_GizmoDragging)
			{
				// Selection lost mid-drag — abandon the in-progress capture.
				m_GizmoDragging = false;
			}

			// Publish the drag state so transform-writing systems (RotatorSystem) skip the selected entity
			// while it's being manipulated — otherwise the animation and the gizmo fight over Rotation and
			// the values jitter through the lossy Euler round-trip.
			selection.GizmoActive = usingGizmo;

			// ---- Mouse picking: left-click in the viewport, not on the gizmo. Only consult ImGuizmo::IsOver()
			// when a gizmo was actually drawn this frame (see gizmoDrawn) -- otherwise its stale cached value
			// blocks picking.
			if (ImGui::IsWindowHovered() && !usingGizmo && !(gizmoDrawn && ImGuizmo::IsOver()) &&
			    input.MousePressedThisFrame.test(0))
			{
				// Use ImGui's mouse position, NOT InputStateSingleton::MousePos: the latter is in a different
				// Y origin (off by the title-bar height, ~23px) from the ImGui screen space that imageStart,
				// the gizmo, and the light gizmos all live in. Mixing them put the pick point ~23px below the
				// cursor -- invisible for large mesh AABBs, fatal for the small light icon hitbox.
				const ImVec2 mouse = ImGui::GetIO().MousePos;
				const float localX = mouse.x - rectMin.x;
				const float localY = mouse.y - rectMin.y;
				// Inside both: a letterbox bar is not the scene, and a cropped image extends past the viewport.
				const bool inViewport = ImGui::IsMouseHoveringRect(imageStart, {imageStart.x + vp.Size.x, imageStart.y + vp.Size.y});
				if (inViewport && localX >= 0.0f && localY >= 0.0f && localX <= rectSize.x && localY <= rectSize.y)
				{
					const bool doubleClick = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);

					// Light icons are screen-space overlays and must beat any mesh under them, so test them on
					// the CPU first regardless of technique — they have no BLAS for the RT path to hit anyway.
					const entt::entity lightHit = PickLightIcon(reg, camRt.ViewProjection, localX, localY, rectSize.x, rectSize.y);
					if (lightHit != entt::null)
					{
						const Entity picked{lightHit, m_World};
						selection.SelectEntity(picked);
						if (doubleClick)
						{
							FrameCameraOnEntity(*m_World, picked.Handle());
						}
					}
					else if (CVars::ShadowsRTActive() || CVars::AoRTActive())
					{
						// RT is live (a TLAS exists): trace the click ray on the GPU for a pixel-accurate mesh
						// pick. The result reads back a frame or two later — poll it below. Stash whether this
						// click was a double so the deferred result can still frame the camera.
						const Ray ray = ScreenPointToRay(localX, localY, rectSize.x, rectSize.y, camRt.ViewProjection);
						ServiceView<RendererService>().RequestPick(ray.Origin, ray.Direction);
						m_PickWasDoubleClick = doubleClick;
						m_PickPending = true;
					}
					else
					{
						// No RT: coarse CPU AABB pick (resolves synchronously).
						const Entity picked{PickEntity(reg, camRt.ViewProjection, localX, localY, rectSize.x, rectSize.y), m_World};
						selection.SelectEntity(picked); // clears any Content-Browser asset selection
						if (picked.IsValid() && doubleClick)
						{
							FrameCameraOnEntity(*m_World, picked.Handle());
						}
					}
				}
			}

			// ---- Positional-light gizmos: wireframe range sphere (point) / cone (spot), drawn on the
			// viewport draw list projected through this camera. Editor-only viz (UE/Unity draw the same);
			// lights are moved with the normal transform gizmo. Tinted by the light color; the selected
			// light is drawn brighter/thicker so it stands out. Drawn here, inside the per-viewport block,
			// so camRt/imageStart/vp are in scope.
			DrawLightGizmos(reg, camRt.ViewProjection, rectMin, rectSize, selection.Selected, IconAtlasId());
		}

		// ---- 2D Scene view toggle: top-left overlay button, lit while the 2D view is on.
		for (const entt::entity e : viewportView)
		{
			const entt::entity camEntity = FindViewportCamera(reg, e);
			if (camEntity == entt::null)
			{
				continue;
			}
			const bool on = reg.all_of<CameraControllerRuntimeComponent>(camEntity) &&
			                reg.Read<CameraControllerRuntimeComponent>(camEntity).View2D;
			ImGui::SetCursorScreenPos(ImVec2(contentMin.x + 8.0f, contentMin.y + 8.0f));
			ImGui::PushStyleColor(ImGuiCol_Button, on ? ImVec4(0.20f, 0.45f, 0.75f, 0.90f) : ImVec4(0.12f, 0.12f, 0.12f, 0.70f));
			if (ImGui::Button("2D##scene2d", ImVec2(32.0f, 28.0f)))
			{
				Toggle2DView(reg, camEntity);
			}
			ImGui::PopStyleColor();
			if (ImGui::IsItemHovered())
			{
				ImGui::SetTooltip("2D Scene view: orthographic, no rotation (2)");
			}
			break;
		}

		// ---- Play/Stop toolbar: a top-CENTER floating overlay (UE5 places play controls at the top of the
		// viewport). Toggles Edit<->Play; in Edit the simulation systems are skipped so the authored scene
		// stays still, and EditorLayer restores the pre-Play snapshot on Stop. Drawn last so it overlays the
		// image; positioned absolutely so it doesn't consume a layout row. UE-style icon: green play
		// triangle (stopped) / amber stop square (playing), on the draw list so it needs no font glyph.
		{
			const bool playing = editorState.IsPlaying();
			constexpr float kBtn = 28.0f;
			constexpr float kTopMargin = 8.0f;

			ImGui::SetCursorScreenPos(ImVec2(contentMin.x + (contentWidth - kBtn) * 0.5f, contentMin.y + kTopMargin));
			if (ImGui::InvisibleButton("##playstop", ImVec2(kBtn, kBtn)))
			{
				if (playing)
				{
					editorState.Current = SimulationStateSingleton::Mode::Edit;
				}
				else if (m_PlayPossess)
				{
					editorState.Current = SimulationStateSingleton::Mode::PlayGame;
					input.GameCaptured = true;
				}
				else if (m_PlayStandalone)
				{
					// The editor world is untouched: the Runtime gets a copy of the current (unsaved) scene.
					auto& notify = SingletonView<EditorNotificationsSingleton>();
					const Ref<Project> project = Project::GetActive();
					const std::filesystem::path ssproj =
					    project ? project->GetProjectDirectory() / project->GetProjectFileName() : std::filesystem::path{};
					const StandalonePlay::LaunchPlan plan =
					    StandalonePlay::PlanLaunch(ssproj, !ssproj.empty() && std::filesystem::exists(ssproj));
					std::string error = plan.Error;
					if (error.empty())
					{
						if (plan.SaveRegistry && !SingletonView<AssetManagerSingleton>().SaveRegistry(project->GetAssetRegistryPath()))
						{
							notify.Push("Could not save the asset registry; unsaved imports may not resolve in the Runtime",
							            EditorToastType::Warning);
						}
						error = StandalonePlay::Launch(SceneSerializer::SerializeToString(*m_World), ssproj);
					}
					if (error.empty())
					{
						notify.Push("Launched standalone Runtime", EditorToastType::Info);
					}
					else
					{
						notify.Push(error, EditorToastType::Error);
					}
				}
				else
				{
					editorState.Current = SimulationStateSingleton::Mode::Play;
				}
			}
			const bool hovered = ImGui::IsItemHovered();

			const ImVec2 bmin = ImGui::GetItemRectMin();
			const ImVec2 bmax = ImGui::GetItemRectMax();
			ImDrawList* dl = ImGui::GetWindowDrawList();
			const ImU32 bg = ImGui::GetColorU32(hovered ? ImVec4(0.30f, 0.14f, 0.02f, 0.95f) : ImVec4(0.08f, 0.07f, 0.04f, 0.85f));
			dl->AddRectFilled(bmin, bmax, bg, 4.0f);
			dl->AddRect(bmin, bmax, ImGui::GetColorU32(ImVec4(0.48f, 0.23f, 0.03f, 1.0f)), 4.0f); // amber border

			const ImVec2 c{(bmin.x + bmax.x) * 0.5f, (bmin.y + bmax.y) * 0.5f};
			constexpr float r = 6.0f;
			if (playing)
			{
				const ImU32 amber = ImGui::GetColorU32(ImVec4(1.00f, 0.65f, 0.19f, 1.0f));
				dl->AddRectFilled(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), amber, 1.0f);
			}
			else
			{
				const ImU32 green = ImGui::GetColorU32(ImVec4(0.30f, 0.85f, 0.30f, 1.0f));
				dl->AddTriangleFilled(ImVec2(c.x - r * 0.7f, c.y - r), ImVec2(c.x - r * 0.7f, c.y + r),
				                      ImVec2(c.x + r, c.y), green);
			}
			if (playing)
			{
				EditorTheme::DrawStatusBlink(dl, ImVec2(bmin.x - 10.0f, c.y), "PLAY", true);
			}
			if (hovered)
			{
				ImGui::SetTooltip(playing            ? "Stop (return to Edit)"
				                  : m_PlayPossess    ? "Play (possess: the game takes keyboard and mouse; Esc releases, Esc again stops)"
				                  : m_PlayStandalone ? "Play Standalone (launch Snowstorm-Runtime with this scene)"
				                                     : "Play (run the scene in the editor)");
			}

			// Play-mode selector: a chevron right of the button. Disabled while playing (mode is fixed for
			// the session, as in UE).
			ImGui::SetCursorScreenPos(ImVec2(contentMin.x + (contentWidth + kBtn) * 0.5f + 2.0f, contentMin.y + kTopMargin));
			ImGui::BeginDisabled(playing);
			if (ImGui::ArrowButton("##playmode", ImGuiDir_Down))
			{
				ImGui::OpenPopup("##playmodepopup");
			}
			ImGui::EndDisabled();
			if (ImGui::BeginPopup("##playmodepopup"))
			{
				if (ImGui::MenuItem("In Editor (Simulate)", nullptr, !m_PlayStandalone && !m_PlayPossess))
				{
					m_PlayStandalone = false;
					m_PlayPossess = false;
				}
				if (ImGui::MenuItem("In Editor (Possess)", nullptr, m_PlayPossess))
				{
					m_PlayStandalone = false;
					m_PlayPossess = true;
				}
				if (ImGui::MenuItem("Standalone (Runtime)", nullptr, m_PlayStandalone))
				{
					m_PlayStandalone = true;
					m_PlayPossess = false;
				}
				ImGui::EndPopup();
			}
		}

		ImGui::End();
		ImGui::PopStyleVar();
	}
}
