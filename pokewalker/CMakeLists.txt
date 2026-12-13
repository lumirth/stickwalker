set(native "${CMAKE_CURRENT_BINARY_DIR}/pw")
set(artwork "${CMAKE_CURRENT_BINARY_DIR}/artwork")
set(SW_RESIDENT_ASSETS_HEADER "" CACHE FILEPATH
    "Resident artwork header extracted from an original Pokewalker ROM")

if(NOT CMAKE_SCRIPT_MODE_FILE)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  set(port_tool "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/port.py")
  file(GLOB_RECURSE patches CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/patches/*")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    ${patches} "${CMAKE_CURRENT_LIST_DIR}/game.txt"
    "${CMAKE_CURRENT_LIST_DIR}/port.py" "${CMAKE_CURRENT_LIST_DIR}/upstream.sha256")
  execute_process(COMMAND ${port_tool} prepare "${native}" COMMAND_ERROR_IS_FATAL ANY)
  if(SW_RESIDENT_ASSETS_HEADER)
    configure_file("${SW_RESIDENT_ASSETS_HEADER}" "${artwork}/rom_assets.h" COPYONLY)
  else()
    configure_file("port/include/rom_assets.h" "${artwork}/rom_assets.h" COPYONLY)
  endif()
endif()

# Compile one definition of each game function. H8-only units are left out.
file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/game.txt" game)
list(TRANSFORM game PREPEND "${native}/")
idf_component_register(
  SRCS
    ${game}
    port/drivers/boot.c
    port/drivers/pw_battery.c
    port/drivers/pw_buzzer.c
    port/drivers/pw_eeprom_m95512_io.c
    port/drivers/pw_nt7508.c
    port/drivers/pw_player_input.c
    port/connect.c
    port/eeprom.c
    port/lifecycle.c
  INCLUDE_DIRS "include"
  PRIV_INCLUDE_DIRS "${artwork}" "port/include" "${native}/include" "port")

# Validate incremental builds too. Unchanged files keep their timestamps.
add_custom_target(check_pw COMMAND ${port_tool} check "${native}" VERBATIM)
add_dependencies(${COMPONENT_LIB} check_pw)
target_compile_features(${COMPONENT_LIB} PUBLIC c_std_11)
target_compile_options(${COMPONENT_LIB} PRIVATE -fno-strict-aliasing -fwrapv -fpack-struct=2
  -Wno-unknown-pragmas -Wno-pointer-to-int-cast -Wno-int-to-pointer-cast)
