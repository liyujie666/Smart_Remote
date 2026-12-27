add_library(sr_host STATIC host.cpp)
target_include_directories(sr_host PUBLIC include)
target_link_libraries(sr_host PUBLIC sr_session)
target_compile_features(sr_host PUBLIC cxx_std_20)
