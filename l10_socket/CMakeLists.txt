find_package(Threads REQUIRED)

# l10 本地库（仅本 Level 使用，不抽到 common）
add_library(l10_sock STATIC sock.c)
target_include_directories(l10_sock PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

add_library(l10_rudp STATIC rudp.c)
target_include_directories(l10_rudp PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(l10_rudp PUBLIC l10_sock)

# 可执行文件
add_executable(l10_ctrl_server ctrl_server.c)
target_link_libraries(l10_ctrl_server PRIVATE l10_rudp ofdm_threadpool ofdm_ber)

add_executable(l10_ctrl_client ctrl_client.c)
target_link_libraries(l10_ctrl_client PRIVATE l10_rudp)

# 已有测试程序接入 CTest
enable_testing()
add_executable(l10_rudp_test rudp_test.c)
target_link_libraries(l10_rudp_test PRIVATE l10_rudp Threads::Threads)
add_test(NAME rudp_test COMMAND l10_rudp_test)

add_executable(l10_sock_test sock_test.c)
target_link_libraries(l10_sock_test PRIVATE l10_sock Threads::Threads)
add_test(NAME sock_test COMMAND l10_sock_test)
