#pragma once

#include <bump_allocator.hpp>

#include <zerox_command_buffer.h>
#include <zerox_entity_section.h>

#include "zerox_memory_map.h"

namespace ZeroX
{
	using ZeroXBridge::EntitySection;
	using ZeroXBridge::CommandBuffer;
	using ZeroXBridge::CommandType;
	using ZeroXBridge::Command;

	class CommandBufferBuilder
	{
	public:
		void reset();

		// TODO(Karim): Need to change type to engine allocator!
		void processRenderDescriptors(const BumpAllocator<16>* allocator, uint64_t offset, const MemoryMap& map);

		const CommandBuffer& getBuffer() const;

		template<CommandType C, typename Params>
		void addCommand(const Params& params)
		{
			Command engineCommand{ .type = C };
			engineCommand.paramData.resize(sizeof(Params));
			std::memcpy(engineCommand.paramData.data(), &params, sizeof(Params));
			m_buffer.commands.push_back(std::move(engineCommand));
		}

	private:
		void processEntitySection(const std::byte* gameMemory, const MemoryMap& map, EntitySection& section, uint64_t index);
		void allocateEntitySection(const MemoryMap& map, EntitySection& section);
		void processBackgroundSection(const std::byte* gameMemory, EntitySection& section, uint64_t index);
		void processSpriteSection(const std::byte* gameMemory, EntitySection& section, uint64_t index);

		CommandBuffer m_buffer;
	};
}
