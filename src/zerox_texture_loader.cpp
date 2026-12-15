#include <filesystem>
#include <stdexcept>

#include <platform.h>

#include "zerox_texture_loader.h"

namespace
{
	using namespace ZeroXBridge;

	std::unique_ptr<platform::Image> loadImage(std::string path, const Texture& texture)
	{
		auto result = platform::loadImage(path.c_str(), false);

		if (!result->isLoaded() || result->getWidth() != texture.width || result->getHeight() != texture.height)
		{
			throw std::runtime_error("Failed to load image from: " + std::string(path));
		}

		return result;
	}
}

namespace ZeroX
{
	std::future<std::unique_ptr<platform::Image>> loadTexture(const std::string& path, const std::string& workingDirectory, const ZeroXBridge::Texture& texture)
	{
		std::filesystem::path imagePath(workingDirectory);

		imagePath /= path;

		imagePath.make_preferred();

		return std::async(std::launch::async, ::loadImage, imagePath.string(), texture);
	}
}