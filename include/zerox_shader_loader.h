#pragma once

#include <vector>

#include <renderer.h>

namespace ZeroX
{
	using namespace ZeroXBridge;

	struct ShaderLoadInstruction
	{
		const char* path			{ nullptr };
		renderer::ShaderType type	{ renderer::ShaderType::VERTEX };
	};

	u32 loadShader(const ShaderLoadInstruction& i);
	std::vector<u32> loadShaders(const std::vector<ShaderLoadInstruction>& instructions);
}
