cmake_minimum_required(VERSION 3.15)
project(gr_lora_receiver)

# Find the package using pkg-config
find_package(PkgConfig REQUIRED)
pkg_check_modules(CARIBOULITE REQUIRED cariboulite)

# Add the executable
add_executable(gr_lora_receiver main.cpp)

# Include directories from the cariboulite package
target_include_directories(gr_lora_receiver PRIVATE ${CARIBOULITE_INCLUDE_DIRS})

# Link against the cariboulite library
target_link_libraries(gr_lora_receiver PRIVATE ${CARIBOULITE_LIBRARIES} -lcariboulite)
