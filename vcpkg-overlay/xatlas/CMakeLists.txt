cmake_minimum_required(VERSION 3.20)
project(xatlas LANGUAGES CXX)

add_library(xatlas STATIC source/xatlas/xatlas.cpp)
target_include_directories(xatlas PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/source/xatlas> $<INSTALL_INTERFACE:include>)
target_compile_features(xatlas PUBLIC cxx_std_11)

install(TARGETS xatlas EXPORT xatlas-targets ARCHIVE DESTINATION lib LIBRARY DESTINATION lib RUNTIME DESTINATION bin)
install(FILES source/xatlas/xatlas.h DESTINATION include)
install(EXPORT xatlas-targets NAMESPACE xatlas:: FILE xatlas-targets.cmake DESTINATION share/xatlas)
install(FILES "${CMAKE_CURRENT_LIST_DIR}/xatlas-config.cmake" DESTINATION share/xatlas)
