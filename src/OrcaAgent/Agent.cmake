# A console app (no GUI or provider runtime) for stdio, CLI and loopback HTTP.
set(_agent_src "${CMAKE_CURRENT_LIST_DIR}")
set(_agent_data "${_agent_src}/../../scripts/ai_assistant/mcp")
add_executable(snapmaker-orca-mcp
    "${_agent_src}/main.cpp" "${_agent_src}/Http.hpp" "${_agent_src}/Protocol.hpp"
    "${_agent_src}/OrcaPipe.hpp" "${_agent_src}/launch.hpp")
target_compile_features(snapmaker-orca-mcp PRIVATE cxx_std_17)
target_link_libraries(snapmaker-orca-mcp PRIVATE nlohmann_json ws2_32 bcrypt)
if(MSVC)
    target_compile_options(snapmaker-orca-mcp PRIVATE /utf-8 /EHsc)
endif()

# Keep both files synchronized on incremental builds, including catalog-only changes.
add_custom_target(snapmaker-orca-mcp-data
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/skills/snapmaker-orca"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_agent_data}/tools.json"
            "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/tools.json"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_agent_data}/skills/snapmaker-orca/SKILL.md"
            "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/skills/snapmaker-orca/SKILL.md"
    VERBATIM)
add_dependencies(snapmaker-orca-mcp snapmaker-orca-mcp-data)
install(TARGETS snapmaker-orca-mcp RUNTIME DESTINATION ".")
install(FILES "${_agent_data}/tools.json" DESTINATION ".")
install(FILES "${_agent_data}/skills/snapmaker-orca/SKILL.md" DESTINATION "skills/snapmaker-orca")
unset(_agent_data)
unset(_agent_src)
