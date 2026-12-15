#include <future>
#include <stdexcept>

#include <platform.h>

#include "zerox_shader_loader.h"

namespace
{
	using namespace ZeroXBridge;

	std::vector<char> loadFile(const char* path)
	{
		const usize size = platform::getFileSize(path);

		if (size == 0)
		{
			throw std::runtime_error("File: " + std::string(path) + " does not exist!");
		}

		std::vector<char> result(size + 1);
		
		if (!platform::readFile(path, result.data(), size))
		{
			throw std::runtime_error("Could not read file: " + std::string(path));
		}

		return result;
	}
}

namespace ZeroX
{
	u32 loadShader(const ShaderLoadInstruction& i)
	{
		auto f = std::async(std::launch::async, ::loadFile, i.path);

		u32 result = renderer::createShader(i.type);

		try
		{
			renderer::setShaderSource(result, f.get().data());
			renderer::compileShader(result);
		}
		catch (const std::exception& e)
		{
			// TODO(Karim)
		}

		return result;
	}

	std::vector<u32> loadShaders(const std::vector<ShaderLoadInstruction>& instructions)
	{
		std::vector<std::future<std::vector<char>>> loadFileFutures;

		loadFileFutures.reserve(instructions.size());

		for (const auto& instruction : instructions)
		{
			loadFileFutures.push_back(std::async(std::launch::async, ::loadFile, instruction.path));
		}

		const usize loadFileCount = loadFileFutures.size();

		std::vector<u32> result;
		result.reserve(loadFileCount);

		for (const auto& instruction : instructions)
		{
			result.push_back(renderer::createShader(instruction.type));
		}

		for (usize i = 0; i < loadFileCount; ++i)
		{
			const u32 shader = result.at(i);

			try
			{
				renderer::setShaderSource(shader, loadFileFutures.at(i).get().data());
				renderer::compileShader(shader);
			}
			catch (const std::exception& e)
			{
				continue;
			}
		}

		return result;
	}
}