include_directories(../onnxruntime/include)
link_directories(../onnxruntime/lib)

add_executable(my_app main.cpp)
target_link_libraries(my_app onnxruntime)