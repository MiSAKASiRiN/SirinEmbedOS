# Optional C++17 app binding. Validate and freeze the inventory at configure time.
function(sirinos_robot_profile target file)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    get_filename_component(file "${file}" ABSOLUTE)
    set(tool "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../Tools/robot_profile.py")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${file}" "${tool}")
    set(dir "${CMAKE_CURRENT_BINARY_DIR}/robot/${target}")
    file(MAKE_DIRECTORY "${dir}")
    execute_process(COMMAND "${Python3_EXECUTABLE}" -B "${tool}" "${file}" "${dir}/RobotProfile.hpp" ${ARGN}
                    COMMAND_ERROR_IS_FATAL ANY)
    target_include_directories(${target} PRIVATE "${dir}")
    target_compile_definitions(${target} PRIVATE SRNOS_APP_ROBOT_HEALTH=1)
endfunction()
