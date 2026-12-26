# Pluminate AI: the engine (a static library without widgets) and its command line.
# Builds on its own; pluminate-pro adds it as a submodule with add_subdirectory().
cmake_minimum_required(VERSION 3.21)
project(pluminate-ai LANGUAGES CXX)
if(APPLE)
  enable_language(OBJCXX)
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
enable_testing()
find_package(Qt6 REQUIRED COMPONENTS Core Network Test)

# Keep UI code out of this library: the IDE, the tests and the command line all link it.
qt_add_library(pluminate_harness STATIC
  AiAdapters.cpp
  AiMockBackend.cpp
  AiRunner.cpp
  AiModelRouter.cpp
  FastHttpClient.cpp
  GoalWorkflow.cpp
  harness/HarnessTypes.cpp
  harness/Images.cpp
  harness/ModelFacts.cpp
  harness/PlanRunner.cpp
  harness/TaskPlan.cpp
  harness/ComplexityClassifier.cpp
  harness/InstructionComposer.cpp
  harness/MemoryStore.cpp
  harness/ContextPacketBuilder.cpp
  harness/ScopeContext.cpp
  harness/ScreenshotCodeLocator.cpp
  harness/HarnessSessionStore.cpp
  harness/WorktreeManager.cpp
  harness/HarnessOrchestrator.cpp
  harness/VoiceRecorder.cpp
  harness/SpeechToText.cpp)
target_include_directories(pluminate_harness PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_CURRENT_SOURCE_DIR}/harness)
target_link_libraries(pluminate_harness PUBLIC Qt6::Core Qt6::Network)
if(APPLE)
  target_sources(pluminate_harness PRIVATE harness/ScreenshotOcr_mac.mm)
  target_link_libraries(pluminate_harness PUBLIC "-framework Vision" "-framework AppKit")
endif()

# Universal UI verification script, looked up beside the executables.
configure_file(scripts/verify_ui.py ${CMAKE_BINARY_DIR}/scripts/verify_ui.py COPYONLY)

# The command line is built only from this repository: the IDE uses just the engine.
if(PROJECT_IS_TOP_LEVEL AND NOT WIN32) # signal handling is POSIX
  qt_add_executable(pluminate-ai cli/main.cpp)
  if(APPLE)
    target_sources(pluminate-ai PRIVATE cli/Clipboard_mac.mm)
    target_link_libraries(pluminate-ai PRIVATE "-framework CoreGraphics")
  endif()
  target_link_libraries(pluminate-ai PRIVATE pluminate_harness)
  # Line editing and history in chat. Without it long pasted lines are cut off on macOS.
  find_library(PL_LIBEDIT edit)
  find_path(PL_LIBEDIT_INCLUDE editline/readline.h)
  if(PL_LIBEDIT AND PL_LIBEDIT_INCLUDE)
    target_link_libraries(pluminate-ai PRIVATE ${PL_LIBEDIT})
    target_compile_definitions(pluminate-ai PRIVATE PL_HAVE_LIBEDIT)
  endif()
  set_target_properties(pluminate-ai PROPERTIES
    MACOSX_BUNDLE FALSE
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
  add_test(NAME harness_cli COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_test.sh $<TARGET_FILE:pluminate-ai>)
  set_tests_properties(harness_cli PROPERTIES TIMEOUT 180)
  find_package(Python3 COMPONENTS Interpreter)
  if(Python3_FOUND)
    add_test(NAME harness_composer COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/composer_test.py $<TARGET_FILE:pluminate-ai>)
    set_tests_properties(harness_composer PROPERTIES TIMEOUT 180)
  endif()
endif()

foreach(name aiadapters goalworkflow aimodelrouter harness voice)
  qt_add_executable(${name}_test tests/${name}_test.cpp)
  target_link_libraries(${name}_test PRIVATE pluminate_harness Qt6::Test)
  set_target_properties(${name}_test PROPERTIES MACOSX_BUNDLE FALSE)
  add_test(NAME ${name} COMMAND ${name}_test)
endforeach()
