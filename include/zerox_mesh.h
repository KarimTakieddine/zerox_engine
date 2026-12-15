#pragma once

#include <mesh_view.hpp>
#include <zerox_types.h>

namespace ZeroX
{
	using namespace ZeroXBridge;

	inline constexpr usize QUAD_VERTEX_COUNT	= 4;
	inline constexpr usize QUAD_TRIANGLE_COUNT	= 6;
	inline constexpr usize COLLIDER_LINE_COUNT	= 8;
	inline constexpr usize DEFAULT_MESH_COUNT	= 2;

	inline constexpr renderer::Vertex kQuadVertices[QUAD_VERTEX_COUNT] = {
		{ { -0.5f, -0.5f, 0.0f }, { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f } },
		{ { -0.5f, 0.5f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f } },
		{ { 0.5f, 0.5f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 0.0f } },
		{ { 0.5f, -0.5f, 0.0f }, { 1.0f, 1.0f, 1.0f }, { 1.0f, 1.0f } }
	};

	inline constexpr u32 kQuadTriangles[QUAD_TRIANGLE_COUNT] = { 0, 2, 1, 0, 3, 2 };
	inline constexpr u32 kColliderLines[COLLIDER_LINE_COUNT] = { 0, 1, 1, 2, 2, 3, 3, 0 };

	inline constexpr renderer::ConstMeshView kQuadMesh = {
		.vertices = std::span<const renderer::Vertex>(kQuadVertices, QUAD_VERTEX_COUNT),
		.elements = std::span<const u32>(kQuadTriangles, QUAD_TRIANGLE_COUNT)
	};

	inline constexpr renderer::ConstMeshView kColliderMesh = {
		.vertices = std::span<const renderer::Vertex>(kQuadVertices, QUAD_VERTEX_COUNT),
		.elements = std::span<const u32>(kColliderLines, COLLIDER_LINE_COUNT)
	};

	inline constexpr renderer::ConstMeshView kDefaultMeshes[DEFAULT_MESH_COUNT] = {
		kQuadMesh,
		kColliderMesh
	};
}
