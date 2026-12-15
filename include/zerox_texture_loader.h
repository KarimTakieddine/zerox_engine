#pragma once

#include <zerox_texture.h>

#include <future>
#include <string>

namespace platform { class Image; }

namespace ZeroX
{
	std::future<std::unique_ptr<platform::Image>> loadTexture(const std::string& path, const std::string& workingDirectory, const ZeroXBridge::Texture& texture);
}
