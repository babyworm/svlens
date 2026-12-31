cmake_minimum_required(VERSION 3.20)
project(conn_audit LANGUAGES CXX)

find_package(slang CONFIG REQUIRED)
add_executable(open_outputs open_outputs.cpp)
target_compile_features(open_outputs PRIVATE cxx_std_20)
target_link_libraries(open_outputs PRIVATE slang::slang)
