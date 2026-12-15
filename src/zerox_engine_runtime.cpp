#include <filesystem>
#include <stdexcept>

#include <glad/gl.h>

#include <glm/gtc/matrix_transform.hpp>

#include <render_buffer.h>

#include <zerox_audio.h>
#include <zerox_engine_functions.h>
#include <zerox_entity_section.h>

#include "config/zerox_config_loader.h"
#include "zerox_command_pool.h"
#include "zerox_engine_input.h"
#include "zerox_engine_logger.h"
#include "zerox_engine_runtime.h"
#include "zerox_glfw_window.h"
#include "zerox_mesh.h"
#include "zerox_miniaudio_player.h"
#include "zerox_shader_loader.h"
#include "zerox_texture_loader.h"
#include "zerox_time.h"

#ifdef _WIN32
#include "zerox_d3d11_device.h"
#include "zerox_wgl_interop.h"
#endif

namespace
{
    bool copyGameLibrary(const std::filesystem::path gameDirectoryPath, const std::filesystem::path& gameLibraryPath, std::filesystem::path& destinationPath, uint64_t suffix)
    {
        const auto filenamePath = gameLibraryPath.filename();

        std::string filename        = filenamePath.string();
        const std::string extension = filenamePath.extension().string();

        const auto pos = filename.find(extension);
        if (pos == std::string::npos)
        {
            LOG_ERROR << "Failed to find extension in game library file";
        }

        filename.insert(pos, "_" + std::to_string(suffix));

        destinationPath = gameDirectoryPath / filename;

        return platform::copyFile(gameLibraryPath.string().c_str(), destinationPath.string().c_str());
    }

    bool reloadGameLibrary(ZeroX::GameLibrary* gameLibrary, const char* parentDirectory, const char* filename, uint64_t counter)
    {
        const std::filesystem::path gameDirectoryPath(parentDirectory);
        const std::filesystem::path gameLibraryPath = gameDirectoryPath / filename;

        if (platform::getFileSize(gameLibraryPath.string().c_str()) == 0)
        {
            LOG_ERROR << "Failed to reload game library: File size is 0";
            return false;
        }

        std::filesystem::path destinationPath;
        if (!::copyGameLibrary(gameDirectoryPath, gameLibraryPath, destinationPath, counter))
        {
            LOG_ERROR << "Failed to reload game library: Failed to copy file from " << gameLibraryPath.string().c_str() << " to " << destinationPath.string().c_str();
            return false;
        }

        if (!gameLibrary->load(destinationPath.string().c_str()))
        {
            LOG_ERROR << "Failed to reload game library: Failed to load library functions from " << destinationPath.string().c_str();
            return false;
        }

        gameLibrary->setWorkingDirectory(parentDirectory);

        return gameLibrary->load(destinationPath.string().c_str());
    }

    inline constexpr size_t getChannelCount(platform::Image::Format format)
    {
        switch (format)
        {
            case platform::Image::Format::RGB:  return 3;
            case platform::Image::Format::RGBA: return 4;
            default:                            return 0;
        }
    }
}

namespace ZeroX
{
    EngineRuntime::EngineRuntime() : m_context(std::make_unique<EngineContext>()), m_renderCommandPool(std::make_unique<CommandPool>()), m_audioCommandPool(std::make_unique<CommandPool>()) { }

    EngineRuntime::~EngineRuntime()
    {
        stopPlayingAudio();
        stopRendering();
    }

    void EngineRuntime::load(const char* configPath)
    {
        AsyncLoadPromise loadPromise;

        auto windowFuture               = loadPromise.window.get_future();
        auto audioPlayerFuture          = loadPromise.audioPlayer.get_future();
        auto gameLibraryFuture          = loadPromise.gameLibrary.get_future();
        auto gameLibraryWatcherFuture   = loadPromise.gameLibraryWatcher.get_future();

        m_context->load(configPath, std::move(loadPromise));

        IWindow* window = windowFuture.get();
        LOG_INFO << "Successfully intialized Window instance. Starting rendering thread...";

        m_renderCommandPool->allocate(64);

        m_rendererThread = std::thread(
            &EngineRuntime::render,
            this, window, m_renderCommandPool.get());

        IAudioPlayer* audioPlayer = audioPlayerFuture.get();
        LOG_INFO << "Successfully intialized audio player. Starting audio thread...";

        m_audioCommandPool->allocate(MAX_AUDIO_COMMANDS);
        m_audioThread = std::thread(
            &EngineRuntime::processAudio,
            this, audioPlayer, m_audioCommandPool.get());

        GameLibrary* gameLibrary = gameLibraryFuture.get();

        BumpAllocator<16> gameAllocator;
        gameAllocator.allocate(16384);

        using ZeroXBridge::EngineHandle;

        ZeroXBridge::EngineFunctions engineFunctions{
            .handle                 = this,
            .getFileSize            = &platform::getFileSize,
            .readFile               = &platform::readFile,
            .submitRenderCommands   = [](EngineHandle handle, const ZeroXBridge::Command* commands, usize count) -> bool { return reinterpret_cast<EngineRuntime*>(handle)->submitRenderCommands(commands, count); },
            .allocateAudio          = [](EngineHandle handle, const char* path, const ZeroXBridge::AudioSound* sound) -> void { reinterpret_cast<EngineRuntime*>(handle)->allocateAudioFile({ .path = path, .sound = *sound }); },
            .playAudio              = [](EngineHandle handle, size_t index) -> void { reinterpret_cast<EngineRuntime*>(handle)->playAudio(index); }
        };

        ZeroXBridge::GameContext gameContext = gameLibrary->getFunctions().initGame(&gameAllocator, &engineFunctions);
        if (!gameContext.input)
        {
            LOG_WARN << "Failed to initialize game library";
        }
        else
        {
            LOG_INFO << "Successfully intialized game library. Monitoring file updates";
        }

        if (!gameLibrary->getFunctions().loadLevel(&gameContext, &gameAllocator, 0))
        {
            LOG_WARN << "Failed to load level at index 0";
        }

        window->setResizeCallback([&](int width, int height) -> void {
            if (width <= 0 || height <= 0) { return; }

#ifdef _WIN32
            m_resizeWidth.store(static_cast<UINT>(width), std::memory_order_release);
            m_resizeHeight.store(static_cast<UINT>(height), std::memory_order_release);
            m_resizeRequested.store(true, std::memory_order_release);
#else
            /*
            * TODO(Karim): Fix this for linux!
            *
            renderer::Frame frame;
            renderer::Command command{ .type = renderer::CommandType::SET_CLIENT_AREA };
            renderer::SetClientAreaCommand clientAreaCommand = {
                .width  = static_cast<uint64_t>(width),
                .height = static_cast<uint64_t>(height)
            };
            std::memcpy(command.data, &clientAreaCommand, sizeof(renderer::SetClientAreaCommand));
            frame.renderCommands.push_back(command);
            while (!renderFrameBuffer.push(frame)) { }*/
#endif
        });

        monitorJoystickConnections();

        uint64_t frameIndex{ 0 };

        GameLibraryWatcher* gameLibraryWatcher = gameLibraryWatcherFuture.get();
        uint64_t libraryChangeCounter{ 0 };

        while (!window->shouldClose())
        {
            window->processEvents();

            updateInput(gameContext.input);

            const uint64_t changeCounter = gameLibraryWatcher->getChangeCounter();
            if (changeCounter != libraryChangeCounter)
            {
                const platform::FileWriteEvent& fileWriteEvent = gameLibraryWatcher->getFileWriteEvent();

                if (!::reloadGameLibrary(gameLibrary, fileWriteEvent.parentDirectory.c_str(), fileWriteEvent.targetFilename.c_str(), changeCounter))
                {
                    LOG_WARN << "Failed to reload game library. Change count is: " << changeCounter;
                }
                else
                {
                    LOG_INFO << "Successfully re-loaded game library. Change count is: " << changeCounter;

                    gameLibrary->getFunctions().setEngineFunctions(&engineFunctions);
                }

                libraryChangeCounter = changeCounter;
            }

            if (!gameLibrary->isLoaded() || !gameLibrary->isValid())
            {
                globalEngineLogger->processMessages();
                continue;
            }

            const uint64_t renderFrameIndex = m_renderFrameIndex.load(std::memory_order_acquire);

            const uint64_t maxQueuedFrames = 4; // TODO(Karim): Find a way to configure this
            if (frameIndex >= maxQueuedFrames)
            {
                int64_t difference = frameIndex - renderFrameIndex;

                if (difference >= maxQueuedFrames)
                {
                    m_renderFrameIndex.wait(renderFrameIndex);
                }
            }

            const double frameDeltaTime = m_frameDeltaTime.load(std::memory_order_acquire);
            /*
                const double alpha      = 2.0 / 61;
                time.smoothDeltaTime    = ( frameDeltaTime * alpha ) + ( time.smoothDeltaTime * (1.0 - alpha) );
            */
            gameLibrary->getFunctions().updateGame(&gameAllocator, frameDeltaTime);

            globalEngineLogger->processMessages();

            ++frameIndex;
        }
    }

    void EngineRuntime::stopRendering()
    {
        m_runRenderer.store(false, std::memory_order_release);

        if (m_rendererThread.joinable())
        {
            m_rendererThread.join();
        }
    }

    void EngineRuntime::stopPlayingAudio()
    {
        while (!m_audioCommandPool->push({ { Command{ .type = CommandType::SHUTDOWN_AUDIO } } }));
        m_runAudio.store(false, std::memory_order_release);
        m_audioCommandSemaphore.release();

        if (m_audioThread.joinable())
        {
            m_audioThread.join();
        }
    }

    bool EngineRuntime::submitRenderCommands(const ZeroXBridge::Command* commands, usize count)
    {
        if (!commands)
        {
            return false;
        }

        CommandBuffer commandBuffer{ .commands = std::vector<ZeroXBridge::Command>(commands, commands + count) };

        while (!m_renderCommandPool->push(commandBuffer));

        return true;
    }

    void EngineRuntime::allocateAudioFile(const AudioFile& file)
    {
        Command allocateAudioCommand{ .type = CommandType::ALLOCATE_AUDIO };

        std::vector<std::byte>& paramData = allocateAudioCommand.paramData;

        const std::string& relativePath = file.path;

        std::filesystem::path absolutePath(m_context->getGameLibrary()->getWorkingDirectory());
        absolutePath /= relativePath;

        const std::string path = absolutePath.string();

        paramData.resize(sizeof(ZeroXBridge::AudioSound) + path.size() + 1);

        std::memcpy(paramData.data(), &file.sound, sizeof(ZeroXBridge::AudioSound));
        std::memcpy(paramData.data() + sizeof(ZeroXBridge::AudioSound), path.data(), path.size());

        while (!m_audioCommandPool->push({ { allocateAudioCommand } }));

        m_audioCommandSemaphore.release();
    }

    void EngineRuntime::playAudio(size_t index)
    {
        Command playAudioCommand{ .type = CommandType::PLAY_AUDIO };

        std::vector<std::byte>& paramData = playAudioCommand.paramData;

        paramData.resize(sizeof(size_t));
        std::memcpy(paramData.data(), &index, sizeof(size_t));

        while (!m_audioCommandPool->push({ { playAudioCommand } }));

        m_audioCommandSemaphore.release();
    }

    void EngineRuntime::render(IWindow* window, CommandPool* commandPool)
    {
        window->bindGraphicsContext();

        int openGLVersion = gladLoadGL(glfwGetProcAddress);
        if (openGLVersion == 0)
        {
            LOG_ERROR << "Failed to initialize rendering logic. Glad 2 GL function loading failed";
            return;
        }

        LOG_INFO
            << "Loaded OpenGL version: "
            << GLAD_VERSION_MAJOR(openGLVersion) << "."
            << GLAD_VERSION_MINOR(openGLVersion);

#ifdef _WIN32
        glfwSwapInterval(0);

        IWindow::Size windowSize = window->getSize();

        const auto* glfwWindow = dynamic_cast<const GLFWWindow*>(window);

        HWND nativeWindowHandle = glfwWindow->getNativeWin32Handle();

        std::unique_ptr<D3D11Device> d3d11Device = std::make_unique<D3D11Device>(
            nativeWindowHandle,
            static_cast<UINT>(windowSize.width),
            static_cast<UINT>(windowSize.height));

        HDC hdc = GetDC(nativeWindowHandle);
        if (!gladLoadWGL(hdc, glfwGetProcAddress))
        {
            LOG_ERROR << "Failed to initialize GLAD WGL logic";
            return;
        }

        renderer::RenderBuffer renderBuffer;
        renderer::initializeRenderBuffer(&renderBuffer);

        ZeroXBridge::Texture renderTexture = {
            .width      = static_cast<u32>(windowSize.width),
            .height     = static_cast<u32>(windowSize.height),
            .format     = ZeroXBridge::TextureFormat::RGBA,
            .wrapModeS  = ZeroXBridge::TextureWrapMode::CLAMP_TO_EDGE,
            .wrapModeT  = ZeroXBridge::TextureWrapMode::CLAMP_TO_EDGE,
            .minFilter  = ZeroXBridge::TextureFilter::LINEAR,
            .magFilter  = ZeroXBridge::TextureFilter::LINEAR
        };

        renderer::setTextureParameters(
            static_cast<u32>(GL_TEXTURE_2D),
            renderBuffer.texture,
            renderTexture.wrapModeS,
            renderTexture.wrapModeT,
            renderTexture.minFilter,
            renderTexture.magFilter,
            true);

        WGLInterop interopLayer(renderBuffer, d3d11Device->getDevice().Get(), d3d11Device->getClientSurface().Get());

        renderer::bindRenderBuffer(&renderBuffer);
#endif

        renderer::Allocator renderAllocator;
        renderAllocator.allocate(8192);

        renderer::allocateApiMemory(&renderAllocator, 5, 2, 2);
        usize graphicsMemoryOffset{ 0 };
        renderer::MutableApiMemory apiMemory = renderer::readApiMemory(&renderAllocator, &graphicsMemoryOffset);
        renderer::initializeApiMemory(apiMemory);
        renderer::ConstApiMemory liveApiMemory = renderer::toConst(apiMemory);

        const usize meshBufferOffset    = graphicsMemoryOffset + renderer::allocateMeshes(&renderAllocator, kDefaultMeshes, DEFAULT_MESH_COUNT);
        const usize shaderOffset        = meshBufferOffset + renderer::allocateMeshBuffers(&renderAllocator, 2, liveApiMemory);

        // Order-independent
        auto quadMeshLive       = renderer::getConstLiveMesh(&renderAllocator, { .index = 0, .offset = graphicsMemoryOffset }, { .index = 0, .offset = meshBufferOffset });
        auto colliderMeshLive   = renderer::getConstLiveMesh(&renderAllocator, { .index = 1, .offset = graphicsMemoryOffset }, { .index = 1, .offset = meshBufferOffset });

        renderer::uploadLiveMesh(quadMeshLive, renderer::DrawType::STATIC);
        renderer::uploadLiveMesh(colliderMeshLive, renderer::DrawType::STATIC);
        //

        std::vector<u32> shaders = loadShaders(
            {
                { .path = "./shaders/unlit_color/vertex.slh", .type = renderer::ShaderType::VERTEX },
                { .path = "./shaders/unlit_color/fragment.slh", .type = renderer::ShaderType::FRAGMENT },
                { .path = "./shaders/background/vertex.slh", .type = renderer::ShaderType::VERTEX },
                { .path = "./shaders/background/fragment.slh", .type = renderer::ShaderType::FRAGMENT },
                { .path = "./shaders/tiled_sprite/vertex.slh", .type = renderer::ShaderType::VERTEX },
                { .path = "./shaders/tiled_sprite/fragment.slh", .type = renderer::ShaderType::FRAGMENT },
                { .path = "./shaders/sprite/vertex.slh", .type = renderer::ShaderType::VERTEX },
                { .path = "./shaders/sprite/fragment.slh", .type = renderer::ShaderType::FRAGMENT },
                { .path = "./shaders/collider/vertex.slh", .type = renderer::ShaderType::VERTEX },
                { .path = "./shaders/collider/fragment.slh", .type = renderer::ShaderType::FRAGMENT }
            }
        );

        const usize shaderProgramOffset = shaderOffset + renderer::allocateShaders(&renderAllocator, shaders.data(), shaders.size());

        std::vector<u32> programs;
        programs.reserve(5);
        for (usize i = 0; i < 5; ++i)
        {
            u32 program = renderer::createShaderProgram();

            renderer::attachShader(program, shaders.at(2 * i));
            renderer::attachShader(program, shaders.at(2 * i + 1));
            renderer::link(program);

            programs.push_back(program);
        }

        const usize shaderVariablesOffset = shaderProgramOffset + renderer::allocateShaderPrograms(&renderAllocator, programs.data(), programs.size());

        usize camerasOffset{ shaderVariablesOffset };
        for (u32 program : programs)
        {
            renderer::allocateShaderVariables(&renderAllocator, program);
            renderer::initializeShaderVariables(&renderAllocator, program, &camerasOffset);
        }

        renderer::Camera camera = {
            .projection = glm::perspective(glm::radians(80.0f), static_cast<f32>(windowSize.width) / windowSize.height, 1.0f, 100.0f), 
            .transform  = glm::mat4(1.0f),
            .view       = glm::lookAtRH(glm::vec3{ 0.0f, 0.0f, 10.0f }, glm::vec3{ 0.0f, 0.0f, 0.0f }, glm::vec3{ 0.0f, 1.0f, 0.0f })
        };

        const usize uniformBufferOffset = camerasOffset + renderer::allocateCameras(&renderAllocator, &camera, 1);

        const char* cameraUniformNames[1] = {
            "c_PVT"
        };

        const usize entityBindingsOffset = uniformBufferOffset + renderer::allocateUniformBuffer(&renderAllocator, 1);
        const renderer::MutableUniformBuffer uniformBuffer = renderer::getUniformBuffer(&renderAllocator, { .index = 0, .offset = uniformBufferOffset });

        const u32 uniformBufferId = renderer::getBuffer(liveApiMemory, 4);

        renderer::initializeUniformBuffer(
            uniformBuffer,
            uniformBufferId,
            programs[0],
            "CameraUniforms",
            cameraUniformNames);

        // TODO(Karim): Move this to batched render logic
        renderer::uploadCameraUniforms(
            renderer::toConst(uniformBuffer),
            camera,
            uniformBufferId);

        const usize renderBatchOffset = entityBindingsOffset + renderer::allocateEntityBindings(&renderAllocator, 4);
        for (usize i = 0; i < 4; ++i)
        {
            renderer::initializeEntityBindings(
                renderer::getProgramView(&renderAllocator, { .index = i + 1, .offset = shaderVariablesOffset }),
                renderer::getEntityBindings(&renderAllocator, { .index = i, .offset = entityBindingsOffset }));
        }

        usize liveBatchOffset   { renderBatchOffset };
        usize frameIndex        { 0 };

        renderer::configureFrameBuffer();

        std::chrono::time_point startTime = std::chrono::steady_clock::now();

        while (m_runRenderer.load(std::memory_order_acquire))
        {
            if (m_resizeRequested.load(std::memory_order_acquire))
            {
                const UINT newWidth     = m_resizeWidth.load(std::memory_order_acquire);
                const UINT newHeight    = m_resizeHeight.load(std::memory_order_acquire);

                interopLayer.release();
                renderer::freeRenderBuffer(&renderBuffer);

                d3d11Device->resizeBuffers(newWidth, newHeight);

                renderer::initializeRenderBuffer(&renderBuffer);
                renderer::setTextureParameters(
                    renderBuffer.texture,
                    GL_TEXTURE_2D,
                    renderTexture.wrapModeS,
                    renderTexture.wrapModeT,
                    renderTexture.minFilter,
                    renderTexture.magFilter,
                    true);

                interopLayer.initialize(renderBuffer, d3d11Device->getDevice().Get(), d3d11Device->getClientSurface().Get());
                renderer::bindRenderBuffer(&renderBuffer);

                glViewport(0, 0, static_cast<int>(newWidth), static_cast<int>(newHeight));

                camera.projection = glm::perspective(
                    glm::radians(80.0f),
                    static_cast<f32>(newWidth) / newHeight,
                    1.0f,
                    100.0f);

                m_resizeRequested.store(false, std::memory_order_release);
            }

            CommandBuffer commandBuffer;
            if (m_renderCommandPool->pop(commandBuffer))
            {
                for (const auto& command : commandBuffer.commands)
                {
                    switch (command.type)
                    {
                    case CommandType::UPLOAD_TEXTURE:
                    {
                        const std::byte* commandData = command.paramData.data();

                        const std::string relativePath(reinterpret_cast<const char*>(commandData));
                        const usize textureIndex            = *reinterpret_cast<const char*>(commandData + relativePath.size() + 1);
                        const ZeroXBridge::Texture* texture = reinterpret_cast<const ZeroXBridge::Texture*>(commandData + relativePath.size() + 1 + sizeof(usize));

                        auto imageFuture = loadTexture(
                            relativePath,
                            m_context->getGameLibrary()->getWorkingDirectory(),
                            *texture);

                        const auto& textures = liveApiMemory.textures;

                        if (textureIndex < textures.size())
                        {
                            try
                            {
                                auto image = imageFuture.get();

                                renderer::uploadTexture(
                                    static_cast<u32>(GL_TEXTURE_2D),
                                    textures.data()[textureIndex],
                                    *texture,
                                    reinterpret_cast<const u8*>(image->getData()));
                            }
                            catch (const std::exception& e)
                            {

                            }
                        }

                        break;
                    }
                    case CommandType::UPLOAD_TEXTURE_ARRAY:
                    {
                        const std::vector<std::byte>& paramData = command.paramData;

                        const std::byte* commandData = command.paramData.data();

                        const auto textureIndex = *reinterpret_cast<const usize*>(commandData);
                        const auto textureCount = *reinterpret_cast<const usize*>(commandData + sizeof(usize));
                        const auto textureData  = *reinterpret_cast<const ZeroXBridge::Texture*>(commandData + 2 * sizeof(usize));

                        std::vector<std::string> textureFiles;
                        textureFiles.reserve(textureCount);
                        usize pathOffset{ 2 * sizeof(usize) + sizeof(Texture) };

                        while (pathOffset < paramData.size())
                        {
                            const std::string path(reinterpret_cast<const char*>(commandData + pathOffset));

                            textureFiles.push_back(path);

                            pathOffset += path.size() + 1;
                        }

                        std::vector<std::future<std::unique_ptr<platform::Image>>> images;
                        for (const auto& textureFile : textureFiles)
                        {
                            images.push_back(loadTexture(textureFile, m_context->getGameLibrary()->getWorkingDirectory(), textureData));
                        }

                        const auto& textures = liveApiMemory.textures;
                        if (textureIndex < textures.size())
                        {
                            std::vector<std::unique_ptr<platform::Image>> loadedImages;
                            std::vector<const u8*> imageData;
                            loadedImages.reserve(images.size());
                            imageData.reserve(textureCount);

                            try
                            {
                                for (auto& f : images)
                                {
                                    loadedImages.push_back(f.get());
                                }

                                for (const auto& i : loadedImages)
                                {
                                    imageData.push_back(reinterpret_cast<const u8*>(i->getData()));
                                }

                                renderer::uploadTextureArray(
                                    textures.data()[textureIndex],
                                    textureData,
                                    imageData.size(),
                                    imageData.data());
                            }
                            catch (const std::exception& e)
                            {

                            }
                        }

                        break;
                    }
                    case CommandType::ALLOCATE_RENDER_BATCH:
                    {
                        const std::byte* commandData = command.paramData.data();

                        const auto entityType     = *reinterpret_cast<const EntitySectionType*>(commandData);
                        const auto entityCount    = *reinterpret_cast<const usize*>(commandData + sizeof(EntitySectionType));

                        u32 program                             { 0 };
                        u32 vertexArray                         { 0 };
                        usize elementCount                      { 0 };
                        renderer::DrawMode drawMode             { renderer::DrawMode::TRIANGLES };
                        const renderer::EntityBindings* bindings{ nullptr };
                        const renderer::MeshBuffers* buffers    { nullptr };

                        switch (entityType)
                        {
                        case EntitySectionType::BACKGROUND:
                            bindings        = renderer::getEntityBindings(&renderAllocator, { .index = 0, .offset = entityBindingsOffset });
                            buffers         = quadMeshLive.buffers;
                            program         = programs[1];
                            vertexArray     = liveApiMemory.vertexArrays.data()[0];
                            elementCount    = 6;
                            break;
                        case EntitySectionType::TILED_SPRITE:
                            bindings        = renderer::getEntityBindings(&renderAllocator, { .index = 1, .offset = entityBindingsOffset });
                            buffers         = quadMeshLive.buffers;
                            program         = programs[2];
                            vertexArray     = liveApiMemory.vertexArrays.data()[0];
                            elementCount    = 6;
                            break;
                        case EntitySectionType::SPRITE:
                            bindings        = renderer::getEntityBindings(&renderAllocator, { .index = 2, .offset = entityBindingsOffset });
                            buffers         = quadMeshLive.buffers;
                            program         = programs[3];
                            vertexArray     = liveApiMemory.vertexArrays.data()[0];
                            elementCount    = 6;
                            break;
                        case EntitySectionType::COLLIDER:
                            bindings        = renderer::getEntityBindings(&renderAllocator, { .index = 3, .offset = entityBindingsOffset });
                            buffers         = colliderMeshLive.buffers;
                            program         = programs[4];
                            vertexArray     = liveApiMemory.vertexArrays.data()[1];
                            elementCount    = 8;
                            drawMode        = renderer::DrawMode::LINES;
                            break;
                        default:
                            break;
                        }

                        const usize currentBatchOffset{ liveBatchOffset };
                        liveBatchOffset += renderer::allocateBatch2D(
                            &renderAllocator,
                            {
                                .bindings       = bindings,
                                .elementCount   = elementCount,
                                .drawMode       = drawMode,
                                .program        = program,
                                .vertexArray    = vertexArray
                            },
                            entityCount
                        );

                        if (liveBatchOffset > currentBatchOffset)
                        {
                            renderer::setVertexLayout(bindings, buffers, program, vertexArray);
                        }

                        break;
                    }
                    case CommandType::UPDATE_RENDER_ENTITY_2D:
                    {
                        const std::byte* commandData = command.paramData.data();

                        const auto batchIndex   = *reinterpret_cast<const usize*>(commandData);
                        const auto entityIndex  = *reinterpret_cast<const usize*>(commandData + sizeof(usize));
                        const auto* entity      = reinterpret_cast<const RenderEntity2D*>(commandData + 2 * sizeof(usize));

                        const auto batch = renderer::getBatchView2D(&renderAllocator, { .index = batchIndex, .offset = renderBatchOffset });

                        const auto& entities = batch.entities;

                        if (entityIndex < entities.size())
                        {
                            entities.data()[entityIndex] = *entity;
                        }

                        break;
                    }
                    case CommandType::SHUTDOWN_RENDERER:
                        // TODO(Karim)
                        m_runRenderer.store(false, std::memory_order_relaxed);
                        break;
                    default:
                        break;
                    }

                    if (!m_runRenderer.load(std::memory_order_relaxed))
                    {
                        break;
                    }
                }
            }

            const glm::vec2 worldDimensions = renderer::getViewportWorldDimensions(
                &camera,
                1.0f,
                10.0f,
                static_cast<f32>(windowSize.width) / windowSize.height);
            
            const glm::vec2 pixelsPerUnit = {
                static_cast<f32>(windowSize.width) / worldDimensions.x,
                static_cast<f32>(windowSize.height) / worldDimensions.y
            };

#ifdef _WIN32
            wglDXLockObjectsNV(interopLayer.getWGLDXDevice(), 1, &interopLayer.getWGLSharedTexture());
            glBindFramebuffer(GL_FRAMEBUFFER, renderBuffer.frameBuffer);
#endif
            renderer::clearFrameBuffer();
            renderer::uploadCameraUniforms(toConst(uniformBuffer), camera, uniformBufferId);
            renderer::renderBatches(&renderAllocator, pixelsPerUnit, renderBatchOffset, entityBindingsOffset);

#ifdef _WIN32
            // TODO(Karim): Explicit glFlush() call here?

            windowSize = window->getSize();

            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            wglDXUnlockObjectsNV(interopLayer.getWGLDXDevice(), 1, &interopLayer.getWGLSharedTexture());

            d3d11Device->copySurfaceToBackBuffer(static_cast<UINT>(windowSize.width), static_cast<UINT>(windowSize.height));
            d3d11Device->getSwapChain()->Present(1, 0);
#else
            window->swapBuffers();
#endif
            const std::chrono::time_point endTime = std::chrono::steady_clock::now();
            const int64_t microseconds            = std::chrono::duration_cast<std::chrono::microseconds>(endTime - startTime).count();
            
            m_frameDeltaTime.store(static_cast<f64>(microseconds) * 0.000001, std::memory_order_release);

            startTime = endTime;

            m_renderFrameIndex.store(frameIndex, std::memory_order_release);
            m_renderFrameIndex.notify_one();

            ++frameIndex;
        }

        // TODO(Karim): Clear render batch memory ( getliveSize - renderBatchOffset )
        // TODO(Karim): Clear entity bindings memory ( getliveSize - entityBindingsOffset )
        // TODO(Karim): Clear uniform buffer memory (...)
        // TODO(Karim): Clear cameras memory (...)
        
        for (u32 program : programs)
        {
            renderer::freeShaderProgram(program);
        }

        for (u32 shader : shaders)
        {
            renderer::freeShader(shader);
        }

        // TODO(Karim): Clear shader program memory (...)
        // TODO(Karim): Clear shaders memory (...)
        // TODO(Karim): Clear Mesh memory (...)

        renderer::freeApiMemory(liveApiMemory);

        // TODO(Karim): Clear Api memory ( should be 0 live bytes post-clear )


#ifdef _WIN32
        renderer::freeRenderBuffer(&renderBuffer);

        ReleaseDC(nativeWindowHandle, hdc);
#endif

/*
#ifdef _WIN32
        glfwSwapInterval(0);

        IWindow::Size windowSize = window->getSize();

        const auto* glfwWindow = dynamic_cast<const GLFWWindow*>(window);

        HWND nativeWindowHandle = glfwWindow->getNativeWin32Handle();

        std::unique_ptr<D3D11Device> d3d11Device = std::make_unique<D3D11Device>(
            nativeWindowHandle,
            static_cast<UINT>(windowSize.width),
            static_cast<UINT>(windowSize.height));

        HDC hdc = GetDC(nativeWindowHandle);
        if (!gladLoadWGL(hdc, glfwGetProcAddress))
        {
            LOG_ERROR << "Failed to initialize GLAD WGL logic";
            return;
        }

        renderer::RenderBuffer renderBuffer;
        renderer::initializeRenderBuffer(&renderBuffer);

        ZeroXBridge::Texture renderBufferParams = {
            .wrapModeS = ZeroXBridge::TextureWrapMode::CLAMP_TO_EDGE,
            .wrapModeT = ZeroXBridge::TextureWrapMode::CLAMP_TO_EDGE,
            .minFilter = ZeroXBridge::TextureFilter::LINEAR,
            .magFilter = ZeroXBridge::TextureFilter::LINEAR
        };

        renderer::setTextureParameters(renderBuffer.textureHandle, GL_TEXTURE_2D, &renderBufferParams, true);

        WGLInterop interopLayer(renderBuffer, d3d11Device->getDevice().Get(), d3d11Device->getClientSurface().Get());

        renderer::bindRenderBuffer(&renderBuffer);
#endif
        constexpr size_t shaderCount{ 10 };
        std::vector<std::vector<char>> shaderFileContents;
        shaderFileContents.reserve(shaderCount);

        auto loadShaderFile = [&shaderFileContents](const char* path) -> void {
            const size_t fileSize = platform::getFileSize(path);
            if (fileSize == 0)
            {
                return;
            }

            std::vector<char> contents(fileSize + 1, '\0');
            if (!platform::readFile(path, contents.data(), fileSize))
            {
                return;
            }

            shaderFileContents.push_back(std::move(contents));
        };

        // TODO(Karim): Could be async!

        loadShaderFile("./shaders/unlit_color/vertex.slh");
        loadShaderFile("./shaders/unlit_color/fragment.slh");
        loadShaderFile("./shaders/background/vertex.slh");
        loadShaderFile("./shaders/background/fragment.slh");
        loadShaderFile("./shaders/sprite/vertex.slh");
        loadShaderFile("./shaders/sprite/fragment.slh");
        loadShaderFile("./shaders/tiled_sprite/vertex.slh");
        loadShaderFile("./shaders/tiled_sprite/fragment.slh");
        loadShaderFile("./shaders/collider/vertex.slh");
        loadShaderFile("./shaders/collider/fragment.slh");

        std::vector<renderer::ShaderLoadInfo> shaders;
        shaders.reserve(10);
        shaders.push_back(renderer::ShaderLoadInfo{ .type = renderer::Shader::Type::VERTEX, .content = shaderFileContents[0].data() });
        shaders.push_back(renderer::ShaderLoadInfo{ .type = renderer::Shader::Type::FRAGMENT, .content = shaderFileContents[1].data() });
        shaders.push_back(renderer::ShaderLoadInfo{ .type = renderer::Shader::Type::VERTEX, .content = shaderFileContents[2].data() });
        shaders.push_back(renderer::ShaderLoadInfo{ .type = renderer::Shader::Type::FRAGMENT, .content = shaderFileContents[3].data() });
        shaders.push_back(renderer::ShaderLoadInfo{ .type = renderer::Shader::Type::VERTEX, .content = shaderFileContents[4].data() });
        shaders.push_back(renderer::ShaderLoadInfo{ .type = renderer::Shader::Type::FRAGMENT, .content = shaderFileContents[5].data() });
        shaders.push_back(renderer::ShaderLoadInfo{ .type = renderer::Shader::Type::VERTEX, .content = shaderFileContents[6].data() });
        shaders.push_back(renderer::ShaderLoadInfo{ .type = renderer::Shader::Type::FRAGMENT, .content = shaderFileContents[7].data() });
        shaders.push_back(renderer::ShaderLoadInfo{ .type = renderer::Shader::Type::VERTEX, .content = shaderFileContents[8].data() });
        shaders.push_back(renderer::ShaderLoadInfo{ .type = renderer::Shader::Type::FRAGMENT, .content = shaderFileContents[9].data() });

        std::vector<std::vector<size_t>> compileIndices;
        compileIndices.reserve(5);
        compileIndices.push_back({ 0, 1 });
        compileIndices.push_back({ 2, 3 });
        compileIndices.push_back({ 4, 5 });
        compileIndices.push_back({ 6, 7 });
        compileIndices.push_back({ 8, 9 });

        std::vector<renderer::ShaderCompileStep> shaderCompileSteps;
        shaderCompileSteps.reserve(compileIndices.size());
        shaderCompileSteps.push_back(renderer::ShaderCompileStep{ .shaderIndices = compileIndices[0].data(), .shaderCount = compileIndices[0].size() });
        shaderCompileSteps.push_back(renderer::ShaderCompileStep{ .shaderIndices = compileIndices[1].data(), .shaderCount = compileIndices[1].size() });
        shaderCompileSteps.push_back(renderer::ShaderCompileStep{ .shaderIndices = compileIndices[2].data(), .shaderCount = compileIndices[2].size() });
        shaderCompileSteps.push_back(renderer::ShaderCompileStep{ .shaderIndices = compileIndices[3].data(), .shaderCount = compileIndices[3].size() });
        shaderCompileSteps.push_back(renderer::ShaderCompileStep{ .shaderIndices = compileIndices[4].data(), .shaderCount = compileIndices[4].size() });

        const std::vector<MeshConfig>& meshConfigs = config.getMeshes();

        // TODO(Karim): This shouldn't be necessary:
        std::vector<renderer::Mesh> meshes;
        meshes.reserve(meshConfigs.size());
        for (const auto& meshConfig : meshConfigs)
        {
            const auto& vertices    = meshConfig.vertices;
            const auto& triangles   = meshConfig.triangles;

            meshes.emplace_back(renderer::Mesh{
                    .vertices       = const_cast<renderer::Vertex*>(vertices.data()),
                    .triangles      = const_cast<unsigned int*>(triangles.data()),
                    .vertexCount    = vertices.size(),
                    .triangleCount  = triangles.size()
                }
            );
        }

        renderer::GraphicsConfig graphicsConfig = {
            .meshes                     = meshes.data(),
            .shaders                    = shaders.data(),
            .cameraEye                  = &config.getCameraEye(),
            .cameraFrustum              = &config.getCameraFrustum(),
            .cameraUniformBuffer        = config.getCameraUniformBuffer().data(),
            .cameraUniformNames         = config.getCameraUniformNames().data(),
            .shaderCompileSteps         = shaderCompileSteps.data(),
            .meshCount                  = meshes.size(),
            .bufferCount                = 5,
            .vertexArrayCount           = config.getVertexArrayCount(),
            .shaderCount                = shaders.size(),
            .shaderProgramCount         = shaderCompileSteps.size(),
            .compileStepCount           = shaderCompileSteps.size()
        };

        renderer::Allocator renderAllocator;
        renderer::allocateGraphicsResources(&renderAllocator, &graphicsConfig);
        renderer::initializeGraphicsResources(&renderAllocator, &graphicsConfig);
        renderer::MutableGraphicsMemory mutableGraphicsMemory = renderer::readGraphicsMemory(&renderAllocator);
        renderer::initializeGraphicsState();

        const IWindow::Size size = window->getSize();
        renderer::setCameraAspectRatio(mutableGraphicsMemory, size.width, size.height);

        uint64_t frameIndex{ 0 };
        auto startTimePoint = std::chrono::steady_clock::now();

        GLint megaTextureId{ 0 };
        
        while (m_runRenderer.load(std::memory_order_acquire))
        {
#ifdef _WIN32
            if (m_resizeRequested.load(std::memory_order_acquire))
            {
                const UINT newWidth     = m_resizeWidth.load(std::memory_order_acquire);
                const UINT newHeight    = m_resizeHeight.load(std::memory_order_acquire);

                interopLayer.release();
                renderer::destroyRenderBuffer(&renderBuffer);

                d3d11Device->resizeBuffers(newWidth, newHeight);

                renderer::initializeRenderBuffer(&renderBuffer);
                renderer::setTextureParameters(renderBuffer.textureHandle, GL_TEXTURE_2D, &renderBufferParams, true);

                interopLayer.initialize(renderBuffer, d3d11Device->getDevice().Get(), d3d11Device->getClientSurface().Get());
                renderer::bindRenderBuffer(&renderBuffer);

                glViewport(0, 0, static_cast<int>(newWidth), static_cast<int>(newHeight));
                renderer::setCameraAspectRatio(mutableGraphicsMemory, static_cast<int>(newWidth), static_cast<int>(newHeight));

                GLint currentTextureId{ 0 };
                glGetIntegerv(GL_TEXTURE_BINDING_2D, &currentTextureId);
                if (currentTextureId != megaTextureId)
                {
                    glBindTexture(GL_TEXTURE_2D, megaTextureId);
                }

                m_resizeRequested.store(false, std::memory_order_release);
            }

            wglDXLockObjectsNV(interopLayer.getWGLDXDevice(), 1, &interopLayer.getWGLSharedTexture());
            glBindFramebuffer(GL_FRAMEBUFFER, renderBuffer.frameBufferHandle);
#endif
            CommandBuffer commandBuffer;
            if (commandPool->pop(commandBuffer))
            {
                for (const auto& command : commandBuffer.commands)
                {
                    std::span<const std::byte> paramsSpan(command.paramData.data(), command.paramData.size());
                    ConstMemoryView paramsView(paramsSpan);

                    switch (command.type)
                    {
                    case CommandType::ALLOCATE_RENDER_BATCH:
                        renderer::handleAllocateBatchCommand(&renderAllocator, mutableGraphicsMemory, *paramsView.read_object<renderer::AllocateBatchCommand>(0).data());
                        mutableGraphicsMemory = renderer::readGraphicsMemory(&renderAllocator);
                        break;
                    case CommandType::UPDATE_ENTITY_TRANSFORM:
                        renderer::handleUpdateTransformCommand(&renderAllocator, mutableGraphicsMemory, *paramsView.read_object<renderer::UpdateTransformCommand>(0).data());
                        break;
                    case CommandType::UPDATE_ENTITY_MATERIAL:
                        renderer::handleUpdateMaterialCommand(&renderAllocator, mutableGraphicsMemory, *paramsView.read_object<renderer::UpdateMaterialCommand>(0).data());
                        break;
                    case CommandType::SET_TEXTURE_LAYER:
                        renderer::handleSetTextureLayerCommand(&renderAllocator, mutableGraphicsMemory, *paramsView.read_object<renderer::SetTextureLayerCommand>(0).data());
                        break;
                    case CommandType::SET_CLIENT_AREA:
                        renderer::handleSetClientAreaCommand(&renderAllocator, mutableGraphicsMemory, *paramsView.read_object<renderer::SetClientAreaCommand>(0).data());
                        break;
                    case CommandType::UPLOAD_TEXTURES:
                    {
                        MemoryCursor<16> commandCursor;

                        auto textures = paramsView.read_contiguous_array<ZeroXBridge::Texture>(0);
                        const size_t textureCount = textures.size();

                        commandCursor.step_array<ZeroXBridge::Texture>(textureCount);

                        std::vector<unsigned char> pixelData;
                        size_t pixelBufferSize{ 0 };
                        uint64_t pixelBufferOffset{ commandCursor.getOffset() };

                        for (size_t i = 0; i < textureCount; ++i)
                        {
                            const ZeroXBridge::Texture* texture = textures.data() + i;

                            const size_t channelCount = renderer::getChannelCount(texture->format);

                            const size_t imageByteSize = static_cast<size_t>(texture->width) * texture->height * channelCount;

                            pixelData.resize(pixelBufferSize + imageByteSize);

                            std::memcpy(pixelData.data() + pixelBufferSize, command.paramData.data() + pixelBufferOffset, imageByteSize);

                            pixelBufferSize += imageByteSize;
                            pixelBufferOffset += imageByteSize;
                        }

                        renderer::uploadTextures(renderer::freezeGraphicsMemory(mutableGraphicsMemory), textureCount, pixelData.data(), textures.data());

                        glGetIntegerv(GL_TEXTURE_BINDING_2D, &megaTextureId);

                        break;
                    }
                    case CommandType::UPLOAD_TEXTURE_ARRAY:
                    {
                        const auto index    = *paramsView.read_object<size_t>(0).data();
                        const auto count    = *paramsView.read_object<size_t>(sizeof(size_t)).data();
                        const auto* texture = paramsView.read_object<ZeroXBridge::Texture>(2 * sizeof(size_t)).data();

                        const size_t channelCount = renderer::getChannelCount(texture->format);
                        if (channelCount == 0)
                        {
                            continue;
                        }

                        const size_t imageByteSize  = static_cast<size_t>(texture->width) * texture->height * channelCount;
                        size_t commandPixelOffset   = 2 * sizeof(size_t) + sizeof(ZeroXBridge::Texture);
                        size_t pixelDataOffset      = 0;

                        std::vector<unsigned char> pixelData(imageByteSize * count);
                        for (size_t i = 0; i < count; ++i)
                        {
                            std::memcpy(pixelData.data() + pixelDataOffset, command.paramData.data() + commandPixelOffset, imageByteSize);

                            pixelDataOffset += imageByteSize;
                            commandPixelOffset += imageByteSize;
                        }

                        renderer::uploadTextureArray(
                            renderer::freezeGraphicsMemory(mutableGraphicsMemory),
                            texture,
                            index,
                            count,
                            pixelData.data()
                        );

                        break;
                    }
                    default:
                        break;
                    }
                }
            }

            renderer::ConstGraphicsMemory renderMemory = renderer::readGraphicsMemory<true>(&renderAllocator);

            const IWindow::Size clientSize = window->getSize();

            const glm::vec2 worldDimensions = renderer::getViewportWorldDimensions(
                mutableGraphicsMemory.camera.data(),
                mutableGraphicsMemory.cameraEye.data(),
                mutableGraphicsMemory.cameraFrustum.data());

            renderer::clearFrameBuffer();
            renderer::render(renderMemory, renderer::getPixelsPerUnit(clientSize.width, clientSize.height, worldDimensions));

#ifdef _WIN32
            // TODO(Karim): Explicit glFlush() call here?

            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            wglDXUnlockObjectsNV(interopLayer.getWGLDXDevice(), 1, &interopLayer.getWGLSharedTexture());

            d3d11Device->copySurfaceToBackBuffer(static_cast<UINT>(clientSize.width), static_cast<UINT>(clientSize.height));
            d3d11Device->getSwapChain()->Present(1, 0);
#else
            window->swapBuffers();
#endif
            auto currentTimePoint       = std::chrono::steady_clock::now();
            int64_t microSecondsElapsed = std::chrono::duration_cast<std::chrono::microseconds>(currentTimePoint - startTimePoint).count();

            m_frameDeltaTime.store(microSecondsElapsed * 0.000001, std::memory_order_release);
            
            startTimePoint = currentTimePoint;

            m_renderFrameIndex.store(frameIndex, std::memory_order_release);
            m_renderFrameIndex.notify_one();

            ++frameIndex;
        }

        renderer::freeGraphicsResources(mutableGraphicsMemory);

#ifdef _WIN32
        renderer::destroyRenderBuffer(&renderBuffer);

        ReleaseDC(nativeWindowHandle, hdc);
#endif */
    }

    void EngineRuntime::processAudio(IAudioPlayer* player, CommandPool* commandPool)
    {
        while (m_runAudio.load(std::memory_order_acquire))
        {
            m_audioCommandSemaphore.acquire();

            CommandBuffer commandBuffer;
            if (commandPool->pop(commandBuffer))
            {
                for (const auto& command : commandBuffer.commands)
                {
                    switch (command.type)
                    {
                    case CommandType::ALLOCATE_AUDIO:
                    {
                        AudioFile file{
                            .path   = std::string(reinterpret_cast<const char*>(command.paramData.data() + sizeof(ZeroXBridge::AudioSound))),
                            .sound  = *reinterpret_cast<const ZeroXBridge::AudioSound*>(command.paramData.data())
                        };

                        player->loadSound(file);

                        break;
                    }
                    case CommandType::PLAY_AUDIO:
                        player->playSound(*reinterpret_cast<const size_t*>(command.paramData.data()));
                        break;
                    case CommandType::SHUTDOWN_AUDIO:
                        // TODO(Karim): Maybe unload sounds etc..?
                        break;
                    }
                }
            }
        }
    }
}