add_executable(stok_editor
    src/auto_cooker.cpp
    src/command_line.cpp
    src/editor_camera.cpp
    src/code_menu.cpp
    src/code_tools.cpp
    src/file_ops.cpp
    src/input_config.cpp
    src/editor_scene.cpp
    src/game_overlay.cpp
    src/player_process.cpp
    src/primitives.cpp
    src/scene_files.cpp
    src/scene_editing.cpp
    src/gizmo.cpp
    src/asset_browser.cpp
    src/asset_filter.cpp
    src/material_editor.cpp
    src/console_filter.cpp
    src/console_panel.cpp
    src/perf_panel.cpp
    src/project_settings.cpp
    src/project_settings_input.cpp
    src/viewport_tools.cpp
    src/scene_panels.cpp
    src/editor_shell.cpp
    src/main.cpp
    src/project_browser.cpp
    src/project_templates.cpp
    src/ui_documents.cpp)
target_link_libraries(stok_editor PRIVATE stok::engine)
add_dependencies(stok_editor stok_shaders stok_engine_assets stok_templates)
stok_target_defaults(stok_editor)
stok_add_icon(stok_editor "Stokbrot Editor")
