# Built-in package declarations. cabbird_add_plugin owns staging and installation.

if(CABBIRD_BUILD_BUILTIN_PLUGINS)
cabbird_add_plugin(RouteCapture
    SOURCES plugins/RouteCapture/plugin.cpp
        plugins/RouteCapture/common/src/kibo_points.cpp
        plugins/RouteCapture/common/src/lua_bridge.cpp
        plugins/RouteCapture/common/src/lua_modules.cpp
        plugins/RouteCapture/common/src/managed.cpp
        plugins/RouteCapture/common/src/teleport.cpp
    MANIFEST plugins/RouteCapture/manifest.json
    PACKAGE_NAME RouteCapture)
target_include_directories(RouteCapture PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/plugins/RouteCapture/common/include"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/RouteCapture")
target_link_libraries(RouteCapture PRIVATE nlohmann_json::nlohmann_json advapi32)
target_compile_options(RouteCapture PRIVATE /utf-8)

# Embed the same catalog data shipped in the package. A clone builds without
# an external dump, data checkout, Python installation or another CMake project.
foreach(route_source IN ITEMS lua data)
    if(route_source STREQUAL "lua")
        set(route_pattern "*.lua")
        set(route_namespace lua_sources)
    else()
        set(route_pattern "*.tsv")
        set(route_namespace data_sources)
    endif()
    set(route_directory "${CMAKE_CURRENT_SOURCE_DIR}/plugins/RouteCapture/assets/${route_source}")
    file(GLOB route_assets CONFIGURE_DEPENDS "${route_directory}/${route_pattern}")
    set(route_header "${CMAKE_CURRENT_BINARY_DIR}/generated/RouteCapture/azur/embedded_${route_source}.hpp")
    add_custom_command(OUTPUT "${route_header}"
        COMMAND "${CMAKE_COMMAND}" "-DSOURCE_DIR=${route_directory}"
            "-DPATTERN=${route_pattern}" "-DNAMESPACE=${route_namespace}"
            "-DOUTPUT=${route_header}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedRouteCaptureSources.cmake"
        DEPENDS ${route_assets} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedRouteCaptureSources.cmake"
        VERBATIM)
    target_sources(RouteCapture PRIVATE "${route_header}")
endforeach()

cabbird_add_plugin(HomeInventory
    SOURCES plugins/HomeInventory/plugin.cpp plugins/HomeInventory/release_assist.cpp
        plugins/HomeInventory/release_scan.cpp
    MANIFEST plugins/HomeInventory/manifest.json
    PACKAGE_NAME HomeInventory)
target_link_libraries(HomeInventory PRIVATE nlohmann_json::nlohmann_json)
target_compile_options(HomeInventory PRIVATE /utf-8)
cabbird_add_plugin(HomeAutomation
    SOURCES plugins/HomeAutomation/plugin.cpp
    MANIFEST plugins/HomeAutomation/manifest.json
    PACKAGE_NAME HomeAutomation)
target_link_libraries(HomeAutomation PRIVATE nlohmann_json::nlohmann_json)
target_compile_options(HomeAutomation PRIVATE /utf-8)
cabbird_add_plugin(WorldTools
    SOURCES plugins/WorldTools/plugin.cpp
    MANIFEST plugins/WorldTools/manifest.json
    PACKAGE_NAME WorldTools)
target_link_libraries(WorldTools PRIVATE nlohmann_json::nlohmann_json)
target_compile_options(WorldTools PRIVATE /utf-8)

cabbird_add_plugin(CombatTools
    SOURCES plugins/CombatTools/plugin.cpp
    MANIFEST plugins/CombatTools/manifest.json
    PACKAGE_NAME CombatTools)
target_link_libraries(CombatTools PRIVATE nlohmann_json::nlohmann_json)
target_compile_options(CombatTools PRIVATE /utf-8)

cabbird_add_plugin(AppearanceTools
    SOURCES plugins/AppearanceTools/plugin.cpp plugins/AppearanceTools/runtime.cpp
        plugins/AppearanceTools/world.cpp plugins/AppearanceTools/world_dorm.cpp
        plugins/AppearanceTools/world_wardrobe.cpp
    MANIFEST plugins/AppearanceTools/manifest.json
    PACKAGE_NAME AppearanceTools)
target_link_libraries(AppearanceTools PRIVATE nlohmann_json::nlohmann_json)
target_compile_options(AppearanceTools PRIVATE /utf-8)

cabbird_add_plugin(ExplorationTools
    SOURCES plugins/ExplorationTools/plugin.cpp
    MANIFEST plugins/ExplorationTools/manifest.json
    PACKAGE_NAME ExplorationTools)
target_link_libraries(ExplorationTools PRIVATE nlohmann_json::nlohmann_json)
target_compile_options(ExplorationTools PRIVATE /utf-8)

cabbird_add_plugin(LuaConsole
    SOURCES plugins/LuaConsole/plugin.cpp
    MANIFEST plugins/LuaConsole/manifest.json
    PACKAGE_NAME LuaConsole)
target_link_libraries(LuaConsole PRIVATE nlohmann_json::nlohmann_json)
target_compile_options(LuaConsole PRIVATE /utf-8)

cabbird_add_plugin(TrialKibo
    SOURCES plugins/TrialKibo/plugin.cpp
    MANIFEST plugins/TrialKibo/manifest.json
    PACKAGE_NAME TrialKibo)
target_link_libraries(TrialKibo PRIVATE nlohmann_json::nlohmann_json)
target_compile_options(TrialKibo PRIVATE /utf-8)

cabbird_add_plugin(EntityOverlay
    SOURCES plugins/EntityOverlay/plugin.cpp
    MANIFEST plugins/EntityOverlay/manifest.json
    PACKAGE_NAME EntityOverlay)
target_link_libraries(EntityOverlay PRIVATE nlohmann_json::nlohmann_json)

if(WIN32)
    target_link_libraries(EntityOverlay PRIVATE bcrypt)
endif()

cabbird_add_plugin(UnityDump
    SOURCES plugins/UnityDump/plugin.cpp
    MANIFEST plugins/UnityDump/manifest.json
    PACKAGE_NAME UnityDump)
target_link_libraries(UnityDump PRIVATE nlohmann_json::nlohmann_json)

cabbird_add_plugin(PlayerCoords
    SOURCES plugins/PlayerCoords/plugin.cpp
    MANIFEST plugins/PlayerCoords/manifest.json
    PACKAGE_NAME PlayerCoords)
target_link_libraries(PlayerCoords PRIVATE nlohmann_json::nlohmann_json)

cabbird_add_plugin(StatusBar
    SOURCES plugins/StatusBar/plugin.cpp
    MANIFEST plugins/StatusBar/manifest.json
    PACKAGE_NAME StatusBar)
target_link_libraries(StatusBar PRIVATE nlohmann_json::nlohmann_json pdh)

cabbird_add_plugin(FakeUID
    SOURCES plugins/FakeUID/plugin.cpp plugins/FakeUID/uid_runtime.cpp
    MANIFEST plugins/FakeUID/manifest.json
    PACKAGE_NAME FakeUID)
target_link_libraries(FakeUID PRIVATE nlohmann_json::nlohmann_json)
target_compile_options(FakeUID PRIVATE /utf-8)

cabbird_add_plugin(PlayerTeleport
    SOURCES plugins/PlayerTeleport/plugin.cpp
    MANIFEST plugins/PlayerTeleport/manifest.json
    PACKAGE_NAME PlayerTeleport)
target_link_libraries(PlayerTeleport PRIVATE nlohmann_json::nlohmann_json)
target_link_libraries(PlayerTeleport PRIVATE shell32)

cabbird_add_plugin(DamageReplay
    SOURCES plugins/DamageReplay/plugin.cpp
    MANIFEST plugins/DamageReplay/manifest.json
    PACKAGE_NAME DamageReplay)

target_link_libraries(DamageReplay PRIVATE nlohmann_json::nlohmann_json)

cabbird_add_plugin(MoveSpeed
    SOURCES plugins/MoveSpeed/plugin.cpp
    MANIFEST plugins/MoveSpeed/manifest.json
    PACKAGE_NAME MoveSpeed)

target_link_libraries(MoveSpeed PRIVATE nlohmann_json::nlohmann_json)

cabbird_add_plugin(StoryTools
    SOURCES plugins/StoryTools/plugin.cpp
    MANIFEST plugins/StoryTools/manifest.json
    PACKAGE_NAME StoryTools)
target_link_libraries(StoryTools PRIVATE nlohmann_json::nlohmann_json)

cabbird_add_plugin(EntityTeleport
    SOURCES plugins/EntityTeleport/plugin.cpp
    MANIFEST plugins/EntityTeleport/manifest.json
    PACKAGE_NAME EntityTeleport)
target_link_libraries(EntityTeleport PRIVATE nlohmann_json::nlohmann_json)

cabbird_add_plugin(FreeFlight
    SOURCES plugins/FreeFlight/plugin.cpp
    MANIFEST plugins/FreeFlight/manifest.json
    PACKAGE_NAME FreeFlight)
target_link_libraries(FreeFlight PRIVATE nlohmann_json::nlohmann_json)

cabbird_add_plugin(GodMode
    SOURCES plugins/GodMode/plugin.cpp
    MANIFEST plugins/GodMode/manifest.json
    PACKAGE_NAME GodMode)

target_link_libraries(GodMode PRIVATE nlohmann_json::nlohmann_json)

cabbird_add_plugin(BuffTools
    SOURCES plugins/BuffTools/plugin.cpp
    MANIFEST plugins/BuffTools/manifest.json
    PACKAGE_NAME BuffTools)
target_link_libraries(BuffTools PRIVATE nlohmann_json::nlohmann_json)

cabbird_add_plugin(NoCameraFade
    SOURCES plugins/NoCameraFade/plugin.cpp
    MANIFEST plugins/NoCameraFade/manifest.json
    PACKAGE_NAME NoCameraFade)

target_link_libraries(NoCameraFade PRIVATE nlohmann_json::nlohmann_json)
target_compile_options(NoCameraFade PRIVATE /utf-8)

cabbird_add_plugin(SpecialKiboMarkers
    SOURCES plugins/SpecialKiboMarkers/plugin.cpp plugins/SpecialKiboMarkers/map_scan.cpp
    MANIFEST plugins/SpecialKiboMarkers/manifest.json
    PACKAGE_NAME SpecialKiboMarkers)
target_link_libraries(SpecialKiboMarkers PRIVATE nlohmann_json::nlohmann_json)

cabbird_add_plugin(MapMarkers
    SOURCES plugins/MapMarkers/plugin.cpp
    MANIFEST plugins/MapMarkers/manifest.json
    PACKAGE_NAME MapMarkers)
target_link_libraries(MapMarkers PRIVATE nlohmann_json::nlohmann_json)
target_compile_options(MapMarkers PRIVATE /utf-8)

cabbird_add_plugin(RarityScan
    SOURCES plugins/RarityScan/plugin.cpp plugins/RarityScan/pet_catch.cpp
    MANIFEST plugins/RarityScan/manifest.json
    PACKAGE_NAME RarityScan)
target_link_libraries(RarityScan PRIVATE nlohmann_json::nlohmann_json)
target_compile_options(RarityScan PRIVATE /utf-8 /EHa)

cabbird_add_plugin(Collectibles
    SOURCES plugins/Collectibles/plugin.cpp
    MANIFEST plugins/Collectibles/manifest.json
    PACKAGE_NAME Collectibles)
target_link_libraries(Collectibles PRIVATE nlohmann_json::nlohmann_json)

cabbird_add_plugin(BetterPose
    SOURCES plugins/BetterPose/plugin.cpp plugins/BetterPose/mmd_retarget.cpp
    MANIFEST plugins/BetterPose/manifest.json
    PACKAGE_NAME BetterPose)
target_link_libraries(BetterPose PRIVATE nlohmann_json::nlohmann_json)
if(WIN32)
    target_link_libraries(BetterPose PRIVATE ole32 shell32 uuid winmm)
endif()
target_compile_options(BetterPose PRIVATE /utf-8)

cabbird_add_plugin(CameraTools
    SOURCES plugins/CameraTools/plugin.cpp
    MANIFEST plugins/CameraTools/manifest.json
    PACKAGE_NAME CameraTools)
target_link_libraries(CameraTools PRIVATE nlohmann_json::nlohmann_json)
target_compile_options(CameraTools PRIVATE /utf-8)

cabbird_add_plugin(NoSkillCD
    SOURCES plugins/NoSkillCD/plugin.cpp
    MANIFEST plugins/NoSkillCD/manifest.json
    PACKAGE_NAME NoSkillCD)

target_link_libraries(NoSkillCD PRIVATE nlohmann_json::nlohmann_json)

cabbird_add_plugin(AutoPuzzle
    SOURCES plugins/AutoPuzzle/plugin.cpp
    MANIFEST plugins/AutoPuzzle/manifest.json
    PACKAGE_NAME AutoPuzzle)
target_link_libraries(AutoPuzzle PRIVATE nlohmann_json::nlohmann_json)

cabbird_add_plugin(AutoLoot
    SOURCES plugins/AutoLoot/plugin.cpp
    MANIFEST plugins/AutoLoot/manifest.json
    PACKAGE_NAME AutoLoot)
target_link_libraries(AutoLoot PRIVATE nlohmann_json::nlohmann_json)

cabbird_add_plugin(FpsUnlock
    SOURCES plugins/FpsUnlock/plugin.cpp
    MANIFEST plugins/FpsUnlock/manifest.json
    PACKAGE_NAME FpsUnlock)
target_link_libraries(FpsUnlock PRIVATE nlohmann_json::nlohmann_json)

cabbird_add_plugin(GlobalSpeed
    SOURCES plugins/GlobalSpeed/plugin.cpp
    MANIFEST plugins/GlobalSpeed/manifest.json
    PACKAGE_NAME GlobalSpeed)
target_link_libraries(GlobalSpeed PRIVATE nlohmann_json::nlohmann_json)

cabbird_add_plugin(AlwaysCrit
    SOURCES plugins/AlwaysCrit/plugin.cpp
    MANIFEST plugins/AlwaysCrit/manifest.json
    PACKAGE_NAME AlwaysCrit)
target_link_libraries(AlwaysCrit PRIVATE nlohmann_json::nlohmann_json)

cabbird_add_plugin(BackgroundMute
    SOURCES plugins/BackgroundMute/plugin.cpp
    MANIFEST plugins/BackgroundMute/manifest.json
    PACKAGE_NAME BackgroundMute)
target_link_libraries(BackgroundMute PRIVATE ole32)
target_compile_options(BackgroundMute PRIVATE /utf-8)

cabbird_add_plugin(CharacterScale
    SOURCES plugins/CharacterScale/plugin.cpp
    MANIFEST plugins/CharacterScale/manifest.json
    PACKAGE_NAME CharacterScale)
target_link_libraries(CharacterScale PRIVATE nlohmann_json::nlohmann_json)
target_compile_options(CharacterScale PRIVATE /utf-8)

# SS_Capture (SS_自动捕捉): the RouteCapture source built without the route define.
cabbird_add_plugin(Capture
    SOURCES plugins/Capture/plugin.cpp
        plugins/RouteCapture/common/src/kibo_points.cpp
        plugins/RouteCapture/common/src/lua_bridge.cpp
        plugins/RouteCapture/common/src/lua_modules.cpp
        plugins/RouteCapture/common/src/managed.cpp
        plugins/RouteCapture/common/src/teleport.cpp
    MANIFEST plugins/Capture/manifest.json
    PACKAGE_NAME Capture)
target_include_directories(Capture PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/plugins/RouteCapture/common/include"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/Capture")
target_link_libraries(Capture PRIVATE nlohmann_json::nlohmann_json advapi32)
target_compile_options(Capture PRIVATE /utf-8)
set(capture_directory "${CMAKE_CURRENT_SOURCE_DIR}/plugins/RouteCapture/assets")
foreach(capture_source IN ITEMS lua data)
    if(capture_source STREQUAL "lua")
        set(capture_pattern "*.lua")
        set(capture_namespace lua_sources)
    else()
        set(capture_pattern "*.tsv")
        set(capture_namespace data_sources)
    endif()
    file(GLOB capture_assets CONFIGURE_DEPENDS "${capture_directory}/${capture_source}/${capture_pattern}")
    set(capture_header "${CMAKE_CURRENT_BINARY_DIR}/generated/Capture/azur/embedded_${capture_source}.hpp")
    add_custom_command(OUTPUT "${capture_header}"
        COMMAND "${CMAKE_COMMAND}" "-DSOURCE_DIR=${capture_directory}/${capture_source}"
            "-DPATTERN=${capture_pattern}" "-DNAMESPACE=${capture_namespace}"
            "-DOUTPUT=${capture_header}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedRouteCaptureSources.cmake"
        DEPENDS ${capture_assets} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedRouteCaptureSources.cmake"
        VERBATIM)
    target_sources(Capture PRIVATE "${capture_header}")
endforeach()

# SS_AutoMill (SS_自动石磨): turns crops into stone mill flours by targets or a black/white list.
cabbird_add_plugin(AutoMill
    SOURCES plugins/AutoMill/plugin.cpp
        plugins/RouteCapture/common/src/lua_bridge.cpp
        plugins/RouteCapture/common/src/lua_modules.cpp
        plugins/RouteCapture/common/src/managed.cpp
    MANIFEST plugins/AutoMill/manifest.json
    PACKAGE_NAME AutoMill)
target_include_directories(AutoMill PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/plugins/RouteCapture/common/include"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/AutoMill")
target_link_libraries(AutoMill PRIVATE nlohmann_json::nlohmann_json)
target_compile_options(AutoMill PRIVATE /utf-8)
foreach(mill_source IN ITEMS lua data)
    if(mill_source STREQUAL "lua")
        set(mill_pattern "*.lua")
        set(mill_namespace lua_sources)
    else()
        set(mill_pattern "*.tsv")
        set(mill_namespace data_sources)
    endif()
    set(mill_directory "${CMAKE_CURRENT_SOURCE_DIR}/plugins/AutoMill/assets/${mill_source}")
    file(GLOB mill_assets CONFIGURE_DEPENDS "${mill_directory}/${mill_pattern}")
    set(mill_header "${CMAKE_CURRENT_BINARY_DIR}/generated/AutoMill/azur/embedded_${mill_source}.hpp")
    add_custom_command(OUTPUT "${mill_header}"
        COMMAND "${CMAKE_COMMAND}" "-DSOURCE_DIR=${mill_directory}"
            "-DPATTERN=${mill_pattern}" "-DNAMESPACE=${mill_namespace}"
            "-DOUTPUT=${mill_header}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedRouteCaptureSources.cmake"
        DEPENDS ${mill_assets} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedRouteCaptureSources.cmake"
        VERBATIM)
    target_sources(AutoMill PRIVATE "${mill_header}")
endforeach()

endif()

# Each preview build refreshes the same package inventory as the release.
get_property(CABBIRD_BUILTIN_PLUGIN_TARGETS GLOBAL PROPERTY CABBIRD_RELEASE_PLUGIN_TARGETS)
if(TARGET cabbird_platform_preview)
    foreach(cabbird_plugin_target IN LISTS CABBIRD_BUILTIN_PLUGIN_TARGETS)
        get_target_property(cabbird_package_name ${cabbird_plugin_target} CABBIRD_PACKAGE_NAME)
        get_target_property(cabbird_manifest ${cabbird_plugin_target} CABBIRD_PACKAGE_MANIFEST)
        get_filename_component(cabbird_package_source "${cabbird_manifest}" DIRECTORY)
        set(cabbird_preview_package "$<TARGET_FILE_DIR:cabbird_platform_preview>/Cabbird/plugins/${cabbird_package_name}")
        add_custom_target(${cabbird_plugin_target}_preview_package
            COMMAND "${CMAKE_COMMAND}"
                "-DCABBIRD_PACKAGE_SOURCE=${cabbird_package_source}"
                "-DCABBIRD_PACKAGE_MANIFEST=${cabbird_manifest}"
                "-DCABBIRD_PACKAGE_DIRECTORY=${cabbird_preview_package}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/sdk/SyncPluginPackage.cmake"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "$<TARGET_FILE:${cabbird_plugin_target}>" "${cabbird_preview_package}/plugin.dll"
            DEPENDS ${cabbird_plugin_target}
            VERBATIM)
        add_dependencies(cabbird_platform_preview ${cabbird_plugin_target}_preview_package)
    endforeach()
endif()
