# "Stokbrot Engine.exe" at the root of the SDK: starts bin\stok_editor.exe, so nobody has to look for it.
add_executable(stok_launcher WIN32 src/main.cpp)
set_target_properties(stok_launcher PROPERTIES OUTPUT_NAME "Stokbrot Engine")
stok_target_defaults(stok_launcher)
stok_add_icon(stok_launcher "Stokbrot Engine")
