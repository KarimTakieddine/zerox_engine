#include <cstring>

#include <renderer.h>

#include <zerox_entity_section.h>
#include <zerox_memory_header.h>
#include <zerox_render_entity.h>

#include <render_command_types.h>

#include "zerox_command_builder.h"

namespace ZeroX
{
	using ZeroXBridge::EntitySectionFlags;
	using ZeroXBridge::EntitySectionType;
	using ZeroXBridge::EntityReadDescriptor;

	void CommandBufferBuilder::reset()
	{
		m_buffer.commands.clear();
	}

	void CommandBufferBuilder::processRenderDescriptors(const BumpAllocator<16>* allocator, uint64_t offset, const MemoryMap& map)
	{
		reset();

		std::byte* start = reinterpret_cast<std::byte*>(allocator->peek());

		const auto* memoryHeader = reinterpret_cast<const ZeroXBridge::MemoryHeader*>(start + offset);

		while (true)
		{
			offset += sizeof(ZeroXBridge::MemoryHeader);

			switch (memoryHeader->type)
			{
			case ZeroXBridge::MemoryType::ENTITY_SECTION:
				for (uint64_t i = 0; i < memoryHeader->count; ++i)
				{
					processEntitySection(start, map, *reinterpret_cast<ZeroXBridge::EntitySection*>(start + offset), i);

					offset += memoryHeader->size;
				}
				break;
			default:
				offset += static_cast<uint64_t>(memoryHeader->count * memoryHeader->size);
				break;
			}

			if (offset == allocator->getLiveSizeInBytes())
			{
				break;
			}

			memoryHeader = reinterpret_cast<const ZeroXBridge::MemoryHeader*>(start + offset);
		}
	}

	void CommandBufferBuilder::processEntitySection(const std::byte* gameMemory, const MemoryMap& map, EntitySection& section, uint64_t index)
	{
		if ( ( section.flags & EntitySectionFlags::ALLOCATE_BATCH ) == EntitySectionFlags::ALLOCATE_BATCH )
		{
			allocateEntitySection(map, section);
		}

		switch (section.type)
		{
		case EntitySectionType::BACKGROUND:
			processBackgroundSection(gameMemory, section, index);
			break;
		case EntitySectionType::SPRITE:
		case EntitySectionType::TILED_SPRITE:
		case EntitySectionType::COLLIDER:
			processSpriteSection(gameMemory, section, index);
			break;
		default:
			break;
		}
	}

	const CommandBuffer& CommandBufferBuilder::getBuffer() const
	{
		return m_buffer;
	}

	void CommandBufferBuilder::allocateEntitySection(const MemoryMap& map, EntitySection& section)
	{
		ShaderProgramType shaderProgramType	{ ShaderProgramType::UNKNOWN };
		VertexArrayType vertexArrayType		{ VertexArrayType::UNKNOWN };
		MeshType meshType					{ MeshType::UNKNOWN };
		renderer::DrawMode drawMode			{ renderer::DrawMode::TRIANGLES };

		switch (section.type)
		{
		case EntitySectionType::BACKGROUND:
		{
			shaderProgramType	= ShaderProgramType::BACKGROUND;
			vertexArrayType		= VertexArrayType::TEXTURED_QUAD;
			meshType			= MeshType::QUAD;

			break;
		}
		case EntitySectionType::SPRITE:
		{
			shaderProgramType	= ShaderProgramType::SPRITE;
			vertexArrayType		= VertexArrayType::TEXTURED_QUAD;
			meshType			= MeshType::QUAD;

			break;
		}
		case EntitySectionType::TILED_SPRITE:
		{
			shaderProgramType	= ShaderProgramType::TILED_SPRITE;
			vertexArrayType		= VertexArrayType::TEXTURED_QUAD;
			meshType			= MeshType::QUAD;

			break;
		}
		case EntitySectionType::COLLIDER:
		{
			shaderProgramType	= ShaderProgramType::COLLIDER;
			vertexArrayType		= VertexArrayType::COLLIDER;
			meshType			= MeshType::COLLIDER;
			drawMode			= renderer::DrawMode::LINES;

			break;
		}
		default:
			return ;
		}

		/*renderer::AllocateBatchCommand allocateBatchCommand = {
			.entityCount		= static_cast<size_t>(section.descriptorCount),
			.drawMode			= drawMode,
			.meshIndex			= map.getMeshIndex(meshType),
			.shaderProgramIndex	= map.getShaderProgramIndex(shaderProgramType),
			.vertexArrayIndex	= map.getVertexArrayIndex(vertexArrayType)
		};

		EngineCommand command{ .type = CommandType::ALLOCATE_RENDER_BATCH };
		command.paramData.resize(sizeof(renderer::AllocateBatchCommand));
		std::memcpy(command.paramData.data(), &allocateBatchCommand, sizeof(renderer::AllocateBatchCommand));
		m_buffer.commands.push_back(std::move(command));*/

		section.flags &= ~EntitySectionFlags::ALLOCATE_BATCH;
	}

	void CommandBufferBuilder::processBackgroundSection(const std::byte* gameMemory, EntitySection& section, uint64_t index)
	{
		for (uint64_t i = 0; i < section.descriptorCount; ++i)
		{
			const EntityReadDescriptor* readDescriptor = section.readDescriptors + i;

			const auto* renderEntity = reinterpret_cast<const ZeroXBridge::RenderEntity*>(
				gameMemory + readDescriptor->start + readDescriptor->offset);

			addCommand<CommandType::UPDATE_ENTITY_TRANSFORM>(renderer::UpdateTransformCommand{
				.transform		= renderEntity->transform,
				.batchIndex		= index,
				.entityIndex	= i
			});

			addCommand<CommandType::UPDATE_ENTITY_MATERIAL>(renderer::UpdateMaterialCommand{
				.material		= renderEntity->material,
				.batchIndex		= index,
				.entityIndex	= i
			});

			renderer::SetTextureLayerCommand setTextureLayerParams;
			setTextureLayerParams.batchIndex	= index;
			setTextureLayerParams.entityIndex	= i;
			setTextureLayerParams.layer			= renderEntity->layer;

			addCommand<CommandType::SET_TEXTURE_LAYER>(setTextureLayerParams);
		}
	}

	void CommandBufferBuilder::processSpriteSection(const std::byte* gameMemory, EntitySection& section, uint64_t index)
	{
		for (uint64_t i = 0; i < section.descriptorCount; ++i)
		{
			const EntityReadDescriptor* readDescriptor = section.readDescriptors + i;

			const auto* renderEntity = reinterpret_cast<const ZeroXBridge::RenderEntity*>(gameMemory + readDescriptor->start + readDescriptor->offset);

			addCommand<CommandType::UPDATE_ENTITY_TRANSFORM>(renderer::UpdateTransformCommand{
				.transform		= renderEntity->transform,
				.batchIndex		= index,
				.entityIndex	= i
			});

			addCommand<CommandType::UPDATE_ENTITY_MATERIAL>(renderer::UpdateMaterialCommand{
				.material		= renderEntity->material,
				.batchIndex		= index,
				.entityIndex	= i
			});
		}
	}
}