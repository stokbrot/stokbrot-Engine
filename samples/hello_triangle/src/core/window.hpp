#pragma once

#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>

#include <string>

namespace stok
{
    class Window
    {
        private:
            void initWindow();
            const int width_;
            const int height_;
            std::string windowName_;
            
            GLFWwindow *window_ = nullptr;

        public:
            Window(int width, int height, std::string windowName);
            ~Window();

            Window(const Window &) = delete;
            Window &operator=(const Window &) = delete;

            bool shouldClose(){return glfwWindowShouldClose(window_);}
            void createWindowSurface(VkInstance instance, VkSurfaceKHR *surface);

            VkExtent2D getExtent() { return {static_cast<uint32_t>(width_), static_cast<uint32_t>(height_)}; }
    };
    
    
    
    
} // namespace stok
