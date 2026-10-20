#include "core/window.hpp"

#include <stdexcept>

namespace stok {
    Window::Window(int width, int height, std::string windowName) : width_{width}, height_{height}, windowName_{windowName} {
        initWindow();
    }

    Window::~Window() {
        glfwDestroyWindow(window_);
        glfwTerminate();
    }

    void Window::initWindow() {
        if (!glfwInit()) {
            throw std::runtime_error("failed to initialize GLFW");
        }

        glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
        glfwWindowHint(GLFW_RESIZABLE, GLFW_FALSE);

        window_ = glfwCreateWindow(width_, height_, windowName_.c_str(), nullptr, nullptr);
        if (!window_) {
            glfwTerminate();
            throw std::runtime_error("failed to create GLFW window");
        } 
    }

    void Window::createWindowSurface(VkInstance instance, VkSurfaceKHR *surface){
       if ( glfwCreateWindowSurface(instance, window_, nullptr, surface) != VK_SUCCESS){
        throw std::runtime_error("failed to create window surface!");
       }
        
    }
}
