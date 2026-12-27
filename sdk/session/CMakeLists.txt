add_library(sr_session STATIC stream_control.cpp viewer.cpp)
target_include_directories(sr_session PUBLIC include)
target_link_libraries(sr_session PUBLIC sr_wire)
target_compile_features(sr_session PUBLIC cxx_std_20)
