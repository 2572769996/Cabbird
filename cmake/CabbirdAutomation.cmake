# Build the release/crafting helpers from source, including their Python runtime.
# Runtime users do not need a separate Python installation.
find_package(Python3 3.12 REQUIRED COMPONENTS Interpreter)
set(CABBIRD_AUTOMATION_BUILD "${CMAKE_CURRENT_BINARY_DIR}/automation")
file(GLOB_RECURSE CABBIRD_AUTOMATION_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/release_bot/*.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/release_bot/templates/*.png"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/craft_bot/*.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/craft_bot/templates/*.png")
add_custom_command(OUTPUT "${CABBIRD_AUTOMATION_BUILD}/ready.stamp"
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tools/build_automation.ps1"
        -Python "${Python3_EXECUTABLE}" -BuildDirectory "${CABBIRD_AUTOMATION_BUILD}"
    DEPENDS ${CABBIRD_AUTOMATION_SOURCES}
        tools/build_automation.ps1 tools/cabbird_automation.py tools/automation_requirements.txt
    VERBATIM)
add_custom_target(cabbird_automation ALL DEPENDS "${CABBIRD_AUTOMATION_BUILD}/ready.stamp")
add_dependencies(RouteCapture cabbird_automation)
install(DIRECTORY "${CABBIRD_AUTOMATION_BUILD}/dist/CabbirdAutomation/"
    DESTINATION Cabbird/tools/automation COMPONENT GameRuntime)
