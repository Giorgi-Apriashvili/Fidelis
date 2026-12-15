add_executable(fidelis src/main.cpp $<$<PLATFORM_ID:Windows>:fidelis.rc>)
target_link_libraries(fidelis PRIVATE fidelis-grading)
