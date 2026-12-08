add_executable(oanda-readonly readonly.cpp)
target_link_libraries(oanda-readonly PRIVATE oanda-v20-cpp)
add_executable(oanda-streams streams.cpp)
target_link_libraries(oanda-streams PRIVATE oanda-v20-cpp)
