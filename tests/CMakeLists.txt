# Platform plugin for the tests. offscreen has no fonts on Windows, where CI
# uses the real "windows" plugin instead (-DVN_TEST_QPA=windows).
set(VN_TEST_QPA offscreen CACHE STRING "QPA platform the tests run on")

find_package(Qt6 REQUIRED COMPONENTS Test)

# Formulas are drawn by the app run as a worker (see MathRenderer.h): every
# program here names the app that was built with it.
# Stands in for the worker in test_math_answers (made before every program
# here gets the real one).
add_executable(fake_math_worker fake_math_worker.cpp)
target_link_libraries(fake_math_worker PRIVATE Qt6::Core)

add_library(vn_test_worker OBJECT test_worker.cpp)
target_link_libraries(vn_test_worker PRIVATE vn_app)
target_compile_definitions(vn_test_worker PRIVATE VN_APP_PATH="$<TARGET_FILE:visnotepad>"
                           VN_TEST_MICROTEX_RES="${VN_MICROTEX_RES_BUILD}")
set_target_properties(vn_test_worker PROPERTIES AUTOMOC OFF)
add_dependencies(vn_test_worker visnotepad)
link_libraries(vn_test_worker)

qt_add_executable(test_mainwindow test_mainwindow.cpp)
target_link_libraries(test_mainwindow PRIVATE vn_app Qt6::Test)
target_compile_definitions(test_mainwindow PRIVATE VN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
add_test(NAME mainwindow COMMAND test_mainwindow)
# The GUI suites run hundreds of test functions (the visual view over 200,
# 90 s here): longer than CI's per-test --timeout 120 on its slowest
# runner, the Intel Mac.
set_tests_properties(mainwindow PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}"
                     TIMEOUT 600)

add_test(NAME core COMMAND cargo test --manifest-path ${PROJECT_SOURCE_DIR}/core/Cargo.toml
                           --target-dir ${CMAKE_BINARY_DIR}/cargo-test)
# The test compiles the crate and its dependencies first (optimised even in
# Debug), which outlasts CI's per-test --timeout on small runners.
set_tests_properties(core PROPERTIES TIMEOUT 600)

qt_add_executable(test_textview test_textview.cpp)
target_link_libraries(test_textview PRIVATE vn_app Qt6::Test)
add_test(NAME textview COMMAND test_textview)
set_tests_properties(textview PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}"
                     TIMEOUT 600)

qt_add_executable(test_find test_find.cpp)
target_link_libraries(test_find PRIVATE vn_app Qt6::Test)
add_test(NAME find COMMAND test_find)
set_tests_properties(find PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_preferences test_preferences.cpp)
target_link_libraries(test_preferences PRIVATE vn_app Qt6::Test)
add_test(NAME preferences COMMAND test_preferences)
set_tests_properties(preferences PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_visualview test_visualview.cpp)
target_link_libraries(test_visualview PRIVATE vn_app Qt6::Test)
target_compile_definitions(test_visualview PRIVATE VN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
add_test(NAME visualview COMMAND test_visualview)
set_tests_properties(visualview PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}"
                     TIMEOUT 600)

qt_add_executable(test_celltext test_celltext.cpp)
target_link_libraries(test_celltext PRIVATE vn_app Qt6::Test)
add_test(NAME celltext COMMAND test_celltext)
set_tests_properties(celltext PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}"
                     TIMEOUT 300)

qt_add_executable(test_follow test_follow.cpp)
target_link_libraries(test_follow PRIVATE vn_app Qt6::Test)
add_test(NAME follow COMMAND test_follow)
set_tests_properties(follow PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}"
                     TIMEOUT 600)

qt_add_executable(test_justify test_justify.cpp)
target_link_libraries(test_justify PRIVATE vn_app Qt6::Test)
add_test(NAME justify COMMAND test_justify)
set_tests_properties(justify PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_copying test_copying.cpp)
target_link_libraries(test_copying PRIVATE vn_app Qt6::Test)
add_test(NAME copying COMMAND test_copying)
set_tests_properties(copying PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_remote_images test_remote_images.cpp)
target_link_libraries(test_remote_images PRIVATE vn_app Qt6::Test)
add_test(NAME remote_images COMMAND test_remote_images)
set_tests_properties(remote_images PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_math test_math.cpp)
target_link_libraries(test_math PRIVATE vn_app Qt6::Test)
if(WIN32)
    # The lock-down check finds the folder of its AppContainer.
    target_link_libraries(test_math PRIVATE userenv)
endif()
add_test(NAME math COMMAND test_math)
set_tests_properties(math PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_math_answers test_math_answers.cpp)
target_link_libraries(test_math_answers PRIVATE vn_app Qt6::Test)
target_compile_definitions(test_math_answers PRIVATE FAKE_MATH_WORKER="$<TARGET_FILE:fake_math_worker>")
add_dependencies(test_math_answers fake_math_worker)
add_test(NAME math_answers COMMAND test_math_answers)
set_tests_properties(math_answers PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_math_async test_math_async.cpp)
target_link_libraries(test_math_async PRIVATE vn_app Qt6::Test)
target_compile_definitions(test_math_async PRIVATE FAKE_MATH_WORKER="$<TARGET_FILE:fake_math_worker>")
add_dependencies(test_math_async fake_math_worker)
add_test(NAME math_async COMMAND test_math_async)
set_tests_properties(math_async PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_files test_files.cpp)
target_link_libraries(test_files PRIVATE vn_app Qt6::Test)
add_test(NAME files COMMAND test_files)
set_tests_properties(files PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_highlighting test_highlighting.cpp)
target_link_libraries(test_highlighting PRIVATE vn_app Qt6::Test)
add_test(NAME highlighting COMMAND test_highlighting)
set_tests_properties(highlighting PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_open test_open.cpp)
target_link_libraries(test_open PRIVATE vn_app Qt6::Test)
add_test(NAME open COMMAND test_open)
set_tests_properties(open PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_session test_session.cpp)
target_link_libraries(test_session PRIVATE vn_app Qt6::Test)
add_test(NAME session COMMAND test_session)
set_tests_properties(session PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_groups test_groups.cpp)
target_link_libraries(test_groups PRIVATE vn_app Qt6::Test)
add_test(NAME groups COMMAND test_groups)
set_tests_properties(groups PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_instance test_instance.cpp)
target_link_libraries(test_instance PRIVATE vn_app Qt6::Test)
target_compile_definitions(test_instance PRIVATE VN_APP_PATH="$<TARGET_FILE:visnotepad>")
add_test(NAME instance COMMAND test_instance)
set_tests_properties(instance PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_markdown_editing test_markdown_editing.cpp)
target_link_libraries(test_markdown_editing PRIVATE vn_app Qt6::Test)
add_test(NAME markdown_editing COMMAND test_markdown_editing)
set_tests_properties(markdown_editing PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_readflow test_readflow.cpp)
target_link_libraries(test_readflow PRIVATE vn_app Qt6::Test)
add_test(NAME readflow COMMAND test_readflow)
set_tests_properties(readflow PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_indentation test_indentation.cpp)
target_link_libraries(test_indentation PRIVATE vn_app Qt6::Test)
add_test(NAME indentation COMMAND test_indentation)
set_tests_properties(indentation PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_theme test_theme.cpp)
target_link_libraries(test_theme PRIVATE vn_app Qt6::Test)
add_test(NAME theme COMMAND test_theme)
set_tests_properties(theme PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(perf_probe perf_probe.cpp)
target_link_libraries(perf_probe PRIVATE vn_app Qt6::Test)
target_link_options(perf_probe PRIVATE -rdynamic)

qt_add_executable(screenshot_tour screenshot_tour.cpp)
target_link_libraries(screenshot_tour PRIVATE vn_app Qt6::Test)

qt_add_executable(test_algorithm_bar test_algorithm_bar.cpp)
target_link_libraries(test_algorithm_bar PRIVATE vn_app Qt6::Test)
add_test(NAME algorithm_bar COMMAND test_algorithm_bar)
set_tests_properties(algorithm_bar PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_formatting test_formatting.cpp)
target_link_libraries(test_formatting PRIVATE vn_app Qt6::Test)
add_test(NAME formatting COMMAND test_formatting)
set_tests_properties(formatting PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_shared_docs test_shared_docs.cpp)
target_link_libraries(test_shared_docs PRIVATE vn_app Qt6::Test)
add_test(NAME shared_docs COMMAND test_shared_docs)
set_tests_properties(shared_docs PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_editor_grid test_editor_grid.cpp)
target_link_libraries(test_editor_grid PRIVATE vn_app Qt6::Test)
add_test(NAME editor_grid COMMAND test_editor_grid)
set_tests_properties(editor_grid PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_links test_links.cpp)
target_link_libraries(test_links PRIVATE vn_app Qt6::Test)
add_test(NAME links COMMAND test_links)
set_tests_properties(links PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_folding test_folding.cpp)
target_link_libraries(test_folding PRIVATE vn_app Qt6::Test)
add_test(NAME folding COMMAND test_folding)
set_tests_properties(folding PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_note_boxes test_note_boxes.cpp)
target_link_libraries(test_note_boxes PRIVATE vn_app Qt6::Test)
add_test(NAME note_boxes COMMAND test_note_boxes)
set_tests_properties(note_boxes PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_print_figures test_print_figures.cpp)
target_link_libraries(test_print_figures PRIVATE vn_app Qt6::Test)
add_test(NAME print_figures COMMAND test_print_figures)
set_tests_properties(print_figures PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_print_fitting test_print_fitting.cpp)
target_link_libraries(test_print_fitting PRIVATE vn_app Qt6::Test)
add_test(NAME print_fitting COMMAND test_print_fitting)
set_tests_properties(print_fitting PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_print_groups test_print_groups.cpp)
target_link_libraries(test_print_groups PRIVATE vn_app Qt6::Test)
add_test(NAME print_groups COMMAND test_print_groups)
set_tests_properties(print_groups PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_print_history test_print_history.cpp)
target_link_libraries(test_print_history PRIVATE vn_app Qt6::Test)
add_test(NAME print_history COMMAND test_print_history)
set_tests_properties(print_history PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_print_items test_print_items.cpp)
target_link_libraries(test_print_items PRIVATE vn_app Qt6::Test)
add_test(NAME print_items COMMAND test_print_items)
set_tests_properties(print_items PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_print_resets test_print_resets.cpp)
target_link_libraries(test_print_resets PRIVATE vn_app Qt6::Test)
add_test(NAME print_resets COMMAND test_print_resets)
set_tests_properties(print_resets PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_printing test_printing.cpp)
target_link_libraries(test_printing PRIVATE vn_app Qt6::Test)
target_compile_definitions(test_printing PRIVATE VN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
add_test(NAME printing COMMAND test_printing)
# Close to CI's per-test --timeout on the slowest runner, the Intel Mac.
set_tests_properties(printing PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}"
                     TIMEOUT 600)

qt_add_executable(test_item_tabs test_item_tabs.cpp)
target_link_libraries(test_item_tabs PRIVATE vn_app Qt6::Test)
add_test(NAME item_tabs COMMAND test_item_tabs)
set_tests_properties(item_tabs PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_layouts test_layouts.cpp)
target_link_libraries(test_layouts PRIVATE vn_app Qt6::Test)
add_test(NAME layouts COMMAND test_layouts)
set_tests_properties(layouts PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_packs test_packs.cpp)
target_link_libraries(test_packs PRIVATE vn_app Qt6::Test)
add_test(NAME packs COMMAND test_packs)
set_tests_properties(packs PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_picture_groups test_picture_groups.cpp)
target_link_libraries(test_picture_groups PRIVATE vn_app Qt6::Test)
add_test(NAME picture_groups COMMAND test_picture_groups)
set_tests_properties(picture_groups PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")

qt_add_executable(test_figure_lightbox test_figure_lightbox.cpp)
target_link_libraries(test_figure_lightbox PRIVATE vn_app Qt6::Test)
add_test(NAME figure_lightbox COMMAND test_figure_lightbox)
set_tests_properties(figure_lightbox PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")
qt_add_executable(test_release_shots test_release_shots.cpp)
target_link_libraries(test_release_shots PRIVATE vn_app Qt6::Test)
target_compile_definitions(test_release_shots PRIVATE VN_APP_PATH="$<TARGET_FILE:visnotepad>"
                           FAKE_MATH_WORKER="$<TARGET_FILE:fake_math_worker>")
add_dependencies(test_release_shots fake_math_worker visnotepad)
add_test(NAME release_shots COMMAND test_release_shots)
set_tests_properties(release_shots PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA}")
# The .deb's launcher and the bundled libcups (scripts/package-deb.sh).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_test(NAME launcher_env COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/test_launcher_env.sh ${PROJECT_SOURCE_DIR})
    set_tests_properties(launcher_env PROPERTIES SKIP_RETURN_CODE 77)
endif()

# Documents have the same pixels on a screen of 72 points to the inch, as
# Qt's macOS screens are (offscreen, set up so), as at 96 dpi: the same test,
# once on each; the first records what it measured for the second.
qt_add_executable(test_screen_points test_screen_points.cpp)
target_link_libraries(test_screen_points PRIVATE vn_app Qt6::Test)
set(screen_points_record "VN_SCREEN_POINTS_RECORD=${CMAKE_CURRENT_BINARY_DIR}/screen_points.json")
add_test(NAME screen_points COMMAND test_screen_points)
set_tests_properties(screen_points PROPERTIES FIXTURES_SETUP screen_points_record
                     ENVIRONMENT "QT_QPA_PLATFORM=${VN_TEST_QPA};${screen_points_record}")
if(VN_TEST_QPA STREQUAL "offscreen")
    # Qt splits the platform's options at every ':', so an absolute path
    # (D:/... on Windows) would be cut short: the file is named from its folder.
    add_test(NAME screen_points_72dpi COMMAND test_screen_points WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
    set_tests_properties(screen_points_72dpi PROPERTIES FIXTURES_REQUIRED screen_points_record ENVIRONMENT
                         "QT_QPA_PLATFORM=offscreen:configfile=offscreen-72dpi.json;${screen_points_record}")
endif()
