#pragma once

#include "core/device.hpp"
#include "core/window.hpp"
#include "graphics/pipeline.hpp"
#include "graphics/swap_chain.hpp"

#include <memory>
#include <vector>

namespace stok {
    class FirstApp {
        public:
            static constexpr int WIDTH = 800;
            static constexpr int HEIGHT = 600;

            FirstApp();
            ~FirstApp();
            
            FirstApp(const FirstApp &) = delete;
            FirstApp &operator=(const FirstApp &) = delete;

            void run();

        private:

            void createPipelineLayout();
            void createPipeline();
            void createCommandBuffers();
            void drawFrame();

            Window window_{WIDTH, HEIGHT, "Hello Vulkan!"};
            Device device_{window_};
            SwapChain swapChain_{device_, window_.getExtent()};
            std::unique_ptr<Pipeline> pipeline_;
            VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
            std::vector<VkCommandBuffer> commandBuffers_;
    };
} // namespace stok
