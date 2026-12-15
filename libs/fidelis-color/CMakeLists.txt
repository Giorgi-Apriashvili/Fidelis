add_library(fidelis-color STATIC src/color_pipeline.cpp)
target_include_directories(fidelis-color PUBLIC include)
target_link_libraries(fidelis-color PUBLIC fidelis-core)
