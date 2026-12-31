cmake_minimum_required(VERSION 3.19)
project(AnimStudio LANGUAGES CXX)

# Anim Studio is a standalone Qt tool. It links no engine or game code: a copy of the game runs as its preview
# (-anim_preview) and is told what to show over its console. Of the engine's folder it only uses the JSON
# header and what puts a child graph and its parent together, which is JSON as well.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Widgets Svg Test)
qt_standard_project_setup()

qt_add_library(AnimStudioCore STATIC
    Theme.h Theme.cpp
    Widgets.h Widgets.cpp
    ListPopup.h ListPopup.cpp
    MetaFile.h MetaFile.cpp
    PreviewProcess.h PreviewProcess.cpp
    PreviewHost.h PreviewHost.cpp
    GameView.h GameView.cpp
    Workspace.h Workspace.cpp
    ModelView.h ModelView.cpp
    BodyPanel.h BodyPanel.cpp
    BodyScreen.h BodyScreen.cpp
    ClipEdit.h ClipEdit.cpp
    TimelineLook.h TimelineLook.cpp
    Timeline.h Timeline.cpp
    ClipPanel.h ClipPanel.cpp
    ClipsScreen.h ClipsScreen.cpp
    MontageData.h MontageData.cpp
    ../Engine/AnimGraph/ChildGraph.h ../Engine/AnimGraph/ChildGraph.cpp
    GraphEdit.h GraphEdit.cpp
    GraphPaint.h GraphPaint.cpp
    GraphFields.h GraphFields.cpp
    GraphCanvas.h GraphCanvas.cpp
    GraphPanel.h GraphPanel.cpp
    MontageTimeline.h MontageTimeline.cpp
    GraphScreen.h GraphScreen.cpp
    MainWindow.h MainWindow.cpp
)
target_include_directories(AnimStudioCore PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/../Engine)
target_link_libraries(AnimStudioCore PUBLIC Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Svg)
if(MSVC)
    # With names for a crash: the .pdb stays beside the program. Eight files at a time: a whole build is minutes otherwise.
    target_compile_options(AnimStudioCore PUBLIC /utf-8 /Zi /MP8)
    target_link_options(AnimStudioCore PUBLIC /DEBUG /OPT:REF /OPT:ICF)
endif()

qt_add_executable(AnimStudio WIN32 main.cpp)
target_link_libraries(AnimStudio PRIVATE AnimStudioCore)

# Drives the window with a mouse and a keyboard of its own and checks what comes of it; saves pictures of the screens.
qt_add_executable(AnimStudioTest Tests/app_test.cpp)
target_link_libraries(AnimStudioTest PRIVATE AnimStudioCore Qt6::Test)
if(WIN32)
    target_link_libraries(AnimStudioTest PRIVATE dbghelp)
endif()

# Copy the Qt runtime next to the program after every build, for the configuration being built.
if(WIN32 AND TARGET Qt6::windeployqt)
    add_custom_command(TARGET AnimStudio POST_BUILD
        COMMAND Qt6::windeployqt --no-translations --no-system-d3d-compiler --no-opengl-sw
                $<IF:$<CONFIG:Debug>,--debug,--release> $<TARGET_FILE:AnimStudio>
        COMMENT "Deploying the Qt runtime")
endif()
