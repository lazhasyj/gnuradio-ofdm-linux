cmake_minimum_required(VERSION 3.16)
project(gnuradio_ofdm_apps VERSION 1.0 LANGUAGES C)

# ---- C 标准 ----
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
# 保持与原手写 gcc 默认行为一致（-std=gnu11）：项目代码依赖 GNU 扩展（如 mmap_bench 用的
# madvise/MADV_SEQUENTIAL 需 _GNU_SOURCE 才暴露）。开启扩展可避免修改任何源码。
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# ---- 默认 Release (-O2 -DNDEBUG) ----
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

# ---- 统一警告级别（与项目现有 -Wall -Wextra 零警告纪律一致，暂不加 -Werror）----
add_compile_options(-Wall -Wextra)

# ---- 统一输出目录（不污染源码树）----
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

# ---- 公共库（消除 l8/l9/l10 的重复拷贝）----
add_subdirectory(common/ber)
add_subdirectory(common/thread_pool)

# ---- 各 Level 子项目 ----
add_subdirectory(mmap_bench)
add_subdirectory(l8_ipc)
add_subdirectory(l9_thread)
add_subdirectory(l10_socket)
add_subdirectory(l14_epoll)
