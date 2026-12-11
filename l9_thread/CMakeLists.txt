add_executable(l9_ctrl_server ctrl_server.c)
target_link_libraries(l9_ctrl_server PRIVATE ofdm_threadpool ofdm_ber)

add_executable(l9_ctrl_client ctrl_client.c)

add_executable(l9_tp_test tp_test.c)
target_link_libraries(l9_tp_test PRIVATE ofdm_threadpool)
