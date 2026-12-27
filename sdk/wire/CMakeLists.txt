add_library(sr_wire STATIC wire.cpp)
target_include_directories(sr_wire PUBLIC include)
target_compile_features(sr_wire PUBLIC cxx_std_20)
