find_package(Threads REQUIRED)

add_library(ofdm_threadpool STATIC thread_pool.c)
target_include_directories(ofdm_threadpool PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(ofdm_threadpool PUBLIC Threads::Threads)
